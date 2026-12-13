#pragma once

#include "runtime/gs/gs_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

// PS2X_VU1_GPU_VERTICES: transport and CPU reference for whole-batch GPU
// vertex processing (op10 + op18 + op26 + op122 + op38) over PATH1.
namespace gsgpubatch
{
    constexpr uint32_t kBatchMagic = 0x31504756u; // "VGP1"
    constexpr uint8_t kNopRegister = 0x0Fu;
    constexpr uint32_t kMaxVertices = 83u;
    constexpr uint32_t kMaxTriangles = 128u;
    constexpr uint32_t kQwordBytes = 16u;

    constexpr uint32_t kFlagFog = 1u << 0;
    constexpr uint32_t kFlagLight = 1u << 1;
    constexpr uint32_t kFlagClamp = 1u << 2;
    constexpr uint32_t kFlagDetail = 1u << 3;
    constexpr uint32_t kFlagScroll = 1u << 4;

    struct RawVertex
    {
        float pos[3];
        float nx;
        float uv[2];
        float ny;
        float nz;
        float rgba[4];
    };
    static_assert(sizeof(RawVertex) == 48u, "RawVertex matches 3 VU1 qwords");

    struct BatchUniforms
    {
        float mvp[4][4];           // vf1..vf4
        float colourScale[4];      // vuData[38]
        float emitColourScale[4];  // vuData[327]
        float fogPoint[4];         // vuData[28]
        float fogScale[4];         // vuData[29]
        float lightDir[3][4];      // vf5..vf7
        float lightCol[3][4];      // vf9..vf11 * intensity * c38.xyz
        float ambient[4];          // vf12 * c38.xyz
        float detailRef[4];        // op58 r0 (vf21)
        float detailDirAlpha[4];   // op58 r1 (vf23 raw: dir.xyz, alphaScale.w)
        float detailProj[4][4];    // op58 r2..r5 (vf17..vf20)
        float uvScale[4];          // op46 multiplier in .x
        uint32_t flags;
        uint32_t vertexCount;
        uint32_t indexCount;
        uint32_t primReg;          // bit 31 = PRE, bits 0..10 = PRIM
    };
    static_assert(sizeof(BatchUniforms) % kQwordBytes == 0u, "BatchUniforms must be qword-aligned");

    struct GpuVertexBatch
    {
        BatchUniforms uniforms{};
        std::vector<RawVertex> vertices;
        std::vector<uint16_t> indices;
        GSDrawState state{};
    };

    inline bool isBatchTag(uint64_t tagLo, uint64_t tagHi)
    {
        const bool oneNopRegister = ((tagLo >> 60) & 0xFu) == 1u && (tagHi & 0xFu) == kNopRegister;
        return oneNopRegister && static_cast<uint32_t>(tagHi >> 32) == kBatchMagic;
    }

    inline uint32_t paddedIndexBytes(uint32_t indexCount)
    {
        const uint32_t raw = indexCount * static_cast<uint32_t>(sizeof(uint16_t));
        return (raw + kQwordBytes - 1u) & ~(kQwordBytes - 1u);
    }

    inline void encodePacket(const GpuVertexBatch &batch, std::vector<uint8_t> &out)
    {
        BatchUniforms uniforms = batch.uniforms;
        uniforms.vertexCount = static_cast<uint32_t>(batch.vertices.size());
        uniforms.indexCount = static_cast<uint32_t>(batch.indices.size());

        const uint32_t vertsBytes = uniforms.vertexCount * static_cast<uint32_t>(sizeof(RawVertex));
        const uint32_t idxBytesPadded = paddedIndexBytes(uniforms.indexCount);
        const uint32_t payloadBytes = static_cast<uint32_t>(sizeof(BatchUniforms)) + vertsBytes + idxBytesPadded;
        const uint32_t payloadQwords = payloadBytes / kQwordBytes;

        out.assign(kQwordBytes + payloadBytes, 0u);
        const uint32_t tag[4] = {
            payloadQwords | 0x8000u, // NLOOP | EOP
            1u << 28,                // PACKED, NREG=1
            kNopRegister,
            kBatchMagic,
        };
        std::memcpy(out.data(), tag, sizeof(tag));
        std::memcpy(out.data() + kQwordBytes, &uniforms, sizeof(uniforms));
        if (vertsBytes > 0u)
            std::memcpy(out.data() + kQwordBytes + sizeof(uniforms), batch.vertices.data(), vertsBytes);
        if (uniforms.indexCount > 0u)
            std::memcpy(out.data() + kQwordBytes + sizeof(uniforms) + vertsBytes,
                        batch.indices.data(), uniforms.indexCount * sizeof(uint16_t));
    }

    inline bool decodePacket(const uint8_t *payload, uint32_t payloadBytes, GpuVertexBatch &out)
    {
        if (payload == nullptr || payloadBytes < sizeof(BatchUniforms))
            return false;

        BatchUniforms uniforms{};
        std::memcpy(&uniforms, payload, sizeof(uniforms));
        if (uniforms.vertexCount == 0u || uniforms.vertexCount > kMaxVertices)
            return false;
        if (uniforms.indexCount > kMaxTriangles * 3u || (uniforms.indexCount % 3u) != 0u)
            return false;

        const uint32_t vertsBytes = uniforms.vertexCount * static_cast<uint32_t>(sizeof(RawVertex));
        const uint32_t idxBytesPadded = paddedIndexBytes(uniforms.indexCount);
        const uint32_t expectedBytes = static_cast<uint32_t>(sizeof(BatchUniforms)) + vertsBytes + idxBytesPadded;
        if (payloadBytes < expectedBytes)
            return false;

        out.uniforms = uniforms;
        out.vertices.resize(uniforms.vertexCount);
        std::memcpy(out.vertices.data(), payload + sizeof(uniforms), vertsBytes);
        out.indices.resize(uniforms.indexCount);
        if (uniforms.indexCount > 0u)
            std::memcpy(out.indices.data(), payload + sizeof(uniforms) + vertsBytes,
                        uniforms.indexCount * sizeof(uint16_t));
        return true;
    }

    struct EvalVertexResult
    {
        float screenX, screenY, screenZ;
        float q;
        float s, t;
        float r, g, b, a;
        float fog;
    };

    // Mirrors the GLSL 330 GPU vertex shader in float arithmetic for unit tests.
    inline EvalVertexResult evalVertexCpuRef(const BatchUniforms &u, const RawVertex &v)
    {
        float clip[4] = {};
        for (int c = 0; c < 4; ++c)
        {
            clip[c] = v.pos[0] * u.mvp[0][c] + v.pos[1] * u.mvp[1][c] +
                      v.pos[2] * u.mvp[2][c] + u.mvp[3][c];
        }
        const float q = (clip[3] != 0.0f) ? (1.0f / clip[3]) : 0.0f;

        float col[4] = {
            v.rgba[0] * u.colourScale[0] + u.colourScale[3],
            v.rgba[1] * u.colourScale[1] + u.colourScale[3],
            v.rgba[2] * u.colourScale[2] + u.colourScale[3],
            v.rgba[3],
        };

        if ((u.flags & kFlagLight) != 0u)
        {
            float lcol[3] = {u.ambient[0], u.ambient[1], u.ambient[2]};
            for (int li = 0; li < 3; ++li)
            {
                const float dotN = v.nx * u.lightDir[li][0] + v.ny * u.lightDir[li][1] +
                                   v.nz * u.lightDir[li][2];
                const float amt = std::max(0.0f, dotN);
                for (int ch = 0; ch < 3; ++ch)
                    lcol[ch] += u.lightCol[li][ch] * amt;
            }
            for (int ch = 0; ch < 3; ++ch)
                col[ch] += lcol[ch];
        }

        if ((u.flags & kFlagClamp) != 0u)
        {
            const float maxRgb = std::max({col[0], col[1], col[2]});
            if (maxRgb > 255.0f)
            {
                const float k = 255.0f / maxRgb;
                col[0] *= k;
                col[1] *= k;
                col[2] *= k;
            }
        }

        float uv[2] = {v.uv[0], v.uv[1]};
        if ((u.flags & kFlagDetail) != 0u)
        {
            const float projX = v.pos[0] * u.detailProj[0][0] + v.pos[1] * u.detailProj[1][0] +
                                v.pos[2] * u.detailProj[2][0] + u.detailProj[3][0];
            const float projY = v.pos[0] * u.detailProj[0][1] + v.pos[1] * u.detailProj[1][1] +
                                v.pos[2] * u.detailProj[2][1] + u.detailProj[3][1];
            uv[0] = projX;
            uv[1] = projY;

            const float sumCol = col[0] + col[1] + col[2] + u.detailProj[0][3];
            const float p = std::max(0.0f, sumCol) * u.detailProj[1][3];
            const float toRef[3] = {
                u.detailRef[0] - v.pos[0],
                u.detailRef[1] - v.pos[1],
                u.detailRef[2] - v.pos[2],
            };
            const float dir[3] = {-u.detailDirAlpha[0], -u.detailDirAlpha[1], -u.detailDirAlpha[2]};
            const float dist2 = (toRef[0] * toRef[0] + toRef[1] * toRef[1] + toRef[2] * toRef[2]) *
                                u.detailProj[3][3];
            const float viewDot = toRef[0] * dir[0] + toRef[1] * dir[1] + toRef[2] * dir[2];
            const float normalDot = dir[0] * v.nx + dir[1] * v.ny + dir[2] * v.nz;
            const int condH = (v.pos[1] - u.detailProj[2][3] < 0.0f) ? 1 : 0;
            const int condS = (0.5f - v.ny < 0.0f) ? 1 : 0;
            const int keep = (condH & condS) - (viewDot < 0.0f ? 1 : 0);
            if (keep < 0 || normalDot < 0.0f)
                col[3] = 0.0f;
            else
                col[3] = (u.detailDirAlpha[3] * p) * (1.0f - std::min(dist2, 1.0f));
        }

        if ((u.flags & kFlagScroll) != 0u)
        {
            uv[0] *= u.uvScale[0];
            uv[1] *= u.uvScale[0];
        }

        for (int ch = 0; ch < 4; ++ch)
            col[ch] = std::floor(std::clamp(col[ch] * u.emitColourScale[ch], 0.0f, 255.0f));

        float fog = 254.0f;
        if ((u.flags & kFlagFog) != 0u)
        {
            const float fDepth = std::clamp(clip[3] * u.fogScale[3] + u.fogPoint[3], 0.0f, 255.0f);
            float dSum = 0.0f;
            for (int ch = 0; ch < 3; ++ch)
                dSum += (v.pos[ch] - u.fogPoint[ch]) * u.fogScale[ch];
            const float fRadial = std::clamp(dSum, 0.0f, 1.0f);
            fog = std::floor(std::clamp(fDepth * fRadial, 0.0f, 255.0f));
        }

        return EvalVertexResult{
            clip[0] * q,
            clip[1] * q,
            clip[2] * q,
            q,
            uv[0] * q,
            uv[1] * q,
            col[0],
            col[1],
            col[2],
            col[3],
            fog,
        };
    }
}
