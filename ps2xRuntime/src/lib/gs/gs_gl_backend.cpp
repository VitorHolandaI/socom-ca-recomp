#include "runtime/gs/gs_gl_backend.h"
#include "gs_gl_renderer.h"
#include "runtime/gs/gs_unclipped_clip_space.h"

#include "external/glad.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>

extern uint32_t g_diagVu1StartPC;
extern uint32_t g_diagVu1XgkickPC;
extern uint32_t g_diagGifPath;
extern uint32_t g_diagLastCmdList[16];
extern uint32_t g_diagLastCmdCount;

void ps2GsNotifyFrameClear();

GSGlBackend::GSGlBackend() = default;

GSGlBackend::~GSGlBackend() = default;

void GSGlBackend::Initialize(uint8_t *vram, uint32_t vramSize)
{
    m_cpu.Initialize(vram, vramSize);
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_pendingCommands.clear();
    m_uploadedTexKeys.clear();
    m_vramKeyToContentKey.clear();
    m_vramKeyToPaletteKeys.clear();
    m_hasGlRender = false;
}

void GSGlBackend::Reset()
{
    m_cpu.Reset();
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_pendingCommands.clear();
    m_uploadedTexKeys.clear();
    m_vramKeyToContentKey.clear();
    m_vramKeyToPaletteKeys.clear();
    m_hasGlRender = false;
    if (m_renderer)
        m_renderer->Reset();
}

namespace
{
    // PS2X_TRACE_GPU_CLIP: share of triangles handed to the GPU clipper, and
    // the first few of them.
    void traceGpuClip(const GSPrimitiveBatch &batch, bool gpuClips)
    {
        static const bool enabled = std::getenv("PS2X_TRACE_GPU_CLIP") != nullptr;
        if (!enabled)
            return;
        static uint64_t triangles = 0u, clipped = 0u;
        ++triangles;
        if (gpuClips && ++clipped <= 12u)
            for (const GSVertex &v : batch.vertices)
                std::fprintf(stderr, "[gpu-clip] tri=%llu x=%g y=%g z=%g q=%g planes=%g,%g,%g,%g,%g unclipped=%d\n",
                             static_cast<unsigned long long>(clipped), v.x, v.y, v.z, v.q,
                             v.clipDistance[0], v.clipDistance[1], v.clipDistance[2], v.clipDistance[3],
                             v.clipDistance[4], v.unclipped ? 1 : 0);
        if ((triangles % 500000u) == 0u)
            std::fprintf(stderr, "[gpu-clip] triangles=%llu gpu_clipped=%llu\n",
                         static_cast<unsigned long long>(triangles), static_cast<unsigned long long>(clipped));
    }
}

bool GSGlBackend::ShouldCullTriangle(const GSPrimitiveBatch &batch) const
{
    const GSDrawState &state = batch.state;
    const auto &v0 = batch.vertices[0];
    const auto &v1 = batch.vertices[1];
    const auto &v2 = batch.vertices[2];
    const auto &ctx = state.context;

    static const bool traceCull = std::getenv("PS2X_GL_TRACE_CULL") != nullptr;
    static const bool traceBadTri = std::getenv("PS2X_TRACE_BAD_TRI") != nullptr;
    static uint64_t totalTris = 0, cZtest = 0, cQ = 0, cZ16 = 0, cSpan = 0;
    static uint32_t sampleCount = 0;
    static uint32_t sQ = 0, sZ16 = 0, sSpan = 0;
    struct DiagCullCounts { uint64_t total = 0, q = 0, z16 = 0, span = 0; };
    static std::map<uint64_t, DiagCullCounts> bySrc;
    const uint64_t srcKey = (static_cast<uint64_t>(g_diagGifPath) << 48) |
                            (static_cast<uint64_t>(g_diagVu1StartPC) << 24) |
                            static_cast<uint64_t>(g_diagVu1XgkickPC);
    if (traceCull || traceBadTri)
    {
        ++totalTris;
        if (traceBadTri)
        {
            ++bySrc[srcKey].total;
            if ((totalTris % 200000u) == 0u)
            {
                std::fprintf(stderr, "[bad-tri-summary] total=%llu\n", static_cast<unsigned long long>(totalTris));
                for (const auto &kv : bySrc)
                {
                    const uint32_t p = static_cast<uint32_t>(kv.first >> 48);
                    const uint32_t spc = static_cast<uint32_t>((kv.first >> 24) & 0xFFFFFFu);
                    const uint32_t xpc = static_cast<uint32_t>(kv.first & 0xFFFFFFu);
                    std::fprintf(stderr, "  path=%u startPC=0x%x xgPC=0x%x total=%llu q<=0=%llu z16=%llu span>=2048=%llu\n",
                                 p, spc, xpc,
                                 static_cast<unsigned long long>(kv.second.total),
                                 static_cast<unsigned long long>(kv.second.q),
                                 static_cast<unsigned long long>(kv.second.z16),
                                 static_cast<unsigned long long>(kv.second.span));
                }
            }
        }
        if (traceCull && (totalTris % 20000u) == 0u)
        {
            std::fprintf(stderr, "[cull-stats] total=%llu ztest0=%llu q<=0=%llu z16=%llu span>=2048=%llu\n",
                         static_cast<unsigned long long>(totalTris),
                         static_cast<unsigned long long>(cZtest),
                         static_cast<unsigned long long>(cQ),
                         static_cast<unsigned long long>(cZ16),
                         static_cast<unsigned long long>(cSpan));
        }
    }

    auto logBadSample = [&](const char *reason, uint32_t &counter, float spanX, float spanY) {
        if (!traceBadTri || totalTris <= 5000u || counter >= 5u)
            return;
        ++counter;
        const int ofx = ctx.xyoffset.ofx >> 4;
        const int ofy = ctx.xyoffset.ofy >> 4;
        std::fprintf(stderr,
                     "[bad-cull:%s] path=%u startPC=0x%x xgPC=0x%x prim=%u fst=%d tme=%d abe=%d alpha=0x%llx test=0x%llx tbp0=%u tpsm=0x%x span=(%.1f,%.1f)\n"
                     "  v0=(%.1f,%.1f,%.1f,%.5f st=%.4f,%.4f rgba=%u,%u,%u,%u)\n"
                     "  v1=(%.1f,%.1f,%.1f,%.5f st=%.4f,%.4f rgba=%u,%u,%u,%u)\n"
                     "  v2=(%.1f,%.1f,%.1f,%.5f st=%.4f,%.4f rgba=%u,%u,%u,%u)\n",
                     reason, g_diagGifPath, g_diagVu1StartPC, g_diagVu1XgkickPC,
                     static_cast<unsigned>(state.prim.type),
                     state.prim.fst ? 1 : 0, state.prim.tme ? 1 : 0, state.prim.abe ? 1 : 0,
                     static_cast<unsigned long long>(ctx.alpha),
                     static_cast<unsigned long long>(ctx.test),
                     ctx.tex0.tbp0, ctx.tex0.psm, spanX, spanY,
                     v0.x - ofx, v0.y - ofy, v0.z, v0.q, v0.s, v0.t, v0.r, v0.g, v0.b, v0.a,
                     v1.x - ofx, v1.y - ofy, v1.z, v1.q, v1.s, v1.t, v1.r, v1.g, v1.b, v1.a,
                     v2.x - ofx, v2.y - ofy, v2.z, v2.q, v2.s, v2.t, v2.r, v2.g, v2.b, v2.a);
        if (std::strcmp(reason, "q<=0") == 0 && counter <= 3u)
        {
            std::fprintf(stderr, "  cmdList(%u):", g_diagLastCmdCount);
            for (uint32_t ci = 0; ci < g_diagLastCmdCount && ci < 16u; ++ci)
                std::fprintf(stderr, " %u", g_diagLastCmdList[ci]);
            std::fprintf(stderr, "\n");
        }
    };

    auto logSample = [&](const char *reason, float spanX, float spanY) {
        if (!traceCull || totalTris <= 5000u || sampleCount >= 8u)
            return;
        ++sampleCount;
        const int ofx = ctx.xyoffset.ofx >> 4;
        const int ofy = ctx.xyoffset.ofy >> 4;
        std::fprintf(stderr,
                     "[cull-sample] reason=%s tbp0=%u zpsm=0x%x span=(%.1f,%.1f) "
                     "v0=(%.1f,%.1f,%.1f,%.4f) v1=(%.1f,%.1f,%.1f,%.4f) v2=(%.1f,%.1f,%.1f,%.4f)\n",
                     reason, ctx.tex0.tbp0, ctx.zbuf.psm, spanX, spanY,
                     v0.x - ofx, v0.y - ofy, v0.z, v0.q,
                     v1.x - ofx, v1.y - ofy, v1.z, v1.q,
                     v2.x - ofx, v2.y - ofy, v2.z, v2.q);
    };

    const bool zte = ((ctx.test >> 16) & 1u) != 0u;
    if (zte && ((ctx.test >> 17) & 3u) == 0u)
    {
        if (traceCull) ++cZtest;
        return true;
    }
    // The tests below reject what a missing clip leaves behind; here the GPU
    // clips, so q <= 0 and huge spans are expected.
    const bool gpuClips = gsunclipped::needsGpuClip(batch.vertices, state.prim.fst);
    traceGpuClip(batch, gpuClips);
    // The VU1 already drops these; kept for a note that comes another way.
    if (gpuClips)
        return gsunclipped::outsideOnePlane(v0.clipDistance, v1.clipDistance, v2.clipDistance);
    static const bool noCull = std::getenv("PS2X_GL_NO_CULL") != nullptr;
    if (noCull)
        return false;
    if (!state.prim.fst && (v0.q <= 0.0f || v1.q <= 0.0f || v2.q <= 0.0f))
    {
        if (traceCull) ++cQ;
        if (traceBadTri) { ++bySrc[srcKey].q; logBadSample("q<=0", sQ, 0.0f, 0.0f); }
        logSample("q<=0", 0.0f, 0.0f);
        return true;
    }
    const uint32_t ztst = zte ? static_cast<uint32_t>((ctx.test >> 17) & 3u) : 1u;
    if (ztst >= 2u && (ctx.zbuf.psm == GS_PSM_Z16 || ctx.zbuf.psm == GS_PSM_Z16S))
    {
        if (v0.z > 65535.0 || v1.z > 65535.0 || v2.z > 65535.0)
        {
            if (traceCull) ++cZ16;
            if (traceBadTri) { ++bySrc[srcKey].z16; logBadSample("z16", sZ16, 0.0f, 0.0f); }
            logSample("z16", 0.0f, 0.0f);
            return true;
        }
    }

    const int ofx = ctx.xyoffset.ofx >> 4;
    const int ofy = ctx.xyoffset.ofy >> 4;
    const float x0 = v0.x - static_cast<float>(ofx);
    const float y0 = v0.y - static_cast<float>(ofy);
    const float x1 = v1.x - static_cast<float>(ofx);
    const float y1 = v1.y - static_cast<float>(ofy);
    const float x2 = v2.x - static_cast<float>(ofx);
    const float y2 = v2.y - static_cast<float>(ofy);
    const float minX = std::min({x0, x1, x2});
    const float maxX = std::max({x0, x1, x2});
    const float minY = std::min({y0, y1, y2});
    const float maxY = std::max({y0, y1, y2});
    if ((maxX - minX) >= 2048.0f || (maxY - minY) >= 2048.0f)
    {
        if (traceCull) ++cSpan;
        if (traceBadTri) { ++bySrc[srcKey].span; logBadSample("span>=2048", sSpan, maxX - minX, maxY - minY); }
        logSample("span>=2048", maxX - minX, maxY - minY);
        return true;
    }
    return false;
}

namespace
{
    // 64-bit words keep the hash of 1-byte texels as cheap as the RGBA one.
    uint64_t hashBytes(const std::vector<uint8_t> &bytes, uint64_t seed)
    {
        uint64_t h = seed;
        size_t i = 0u;
        for (; i + 8u <= bytes.size(); i += 8u)
        {
            uint64_t word = 0u;
            std::memcpy(&word, bytes.data() + i, sizeof(word));
            h = (h ^ word) * 1099511628211ull;
        }
        for (; i < bytes.size(); ++i)
            h = (h ^ bytes[i]) * 1099511628211ull;
        return h;
    }
}

void GSGlBackend::AttachPalettedTexture(GSGlCommand &cmd, const GSDrawState &state, uint64_t vramKey)
{
    auto mapIt = m_vramKeyToPaletteKeys.find(vramKey);
    if (mapIt != m_vramKeyToPaletteKeys.end() &&
        m_uploadedTexKeys.count(mapIt->second[0]) != 0u && m_uploadedTexKeys.count(mapIt->second[1]) != 0u)
    {
        cmd.paletted = true;
        cmd.textureKey = mapIt->second[0];
        cmd.clutKey = mapIt->second[1];
        return;
    }

    auto indices = std::make_shared<std::vector<uint8_t>>();
    std::array<uint32_t, 256> palette{};
    if (!m_cpu.DecodeTextureIndices(state, *indices, palette) || indices->empty())
        return;

    uint64_t h = hashBytes(*indices, 0xCBF29CE484222325ull ^ 0x50414C54ull);
    h = (h ^ state.textureWidth) * 1099511628211ull;
    h = (h ^ state.textureHeight) * 1099511628211ull;
    const uint64_t indexKey = h | 1ull;
    uint64_t c = 0x84222325CBF29CE4ull;
    for (const uint32_t entry : palette)
        c = (c ^ entry) * 1099511628211ull;
    const uint64_t clutKey = c | 1ull;

    if (m_vramKeyToPaletteKeys.size() > 8192u)
        m_vramKeyToPaletteKeys.clear();
    m_vramKeyToPaletteKeys[vramKey] = {indexKey, clutKey};
    cmd.paletted = true;
    cmd.textureKey = indexKey;
    cmd.clutKey = clutKey;
    static uint64_t decoded = 0u;
    if ((++decoded & (decoded - 1u)) == 0u)
        std::fprintf(stderr, "[gs-gl] paltex: %llu paletted textures decoded\n",
                     static_cast<unsigned long long>(decoded));
    if (m_uploadedTexKeys.insert(indexKey).second)
        cmd.indexPixels = std::move(indices);
    if (m_uploadedTexKeys.insert(clutKey).second)
        cmd.clutPixels = std::make_shared<std::vector<uint32_t>>(palette.begin(), palette.end());
}

void GSGlBackend::AttachTexture(GSGlCommand &cmd, const GSDrawState &state)
{
    if (!state.prim.tme)
        return;
    const uint64_t vramKey = m_cpu.ComputeTextureKey(state);
    static const bool paltex = std::getenv("PS2X_GL_PALTEX") != nullptr;
    if (paltex && GSCpuBackend::IsIndexedTexture(state.context.tex0.psm))
    {
        AttachPalettedTexture(cmd, state, vramKey);
        return;
    }
    auto mapIt = m_vramKeyToContentKey.find(vramKey);
    if (mapIt != m_vramKeyToContentKey.end() &&
        m_uploadedTexKeys.find(mapIt->second) != m_uploadedTexKeys.end())
    {
        cmd.textureKey = mapIt->second;
        return;
    }

    auto pixels = std::make_shared<std::vector<uint32_t>>();
    if (!m_cpu.DecodeTextureRgba(state, *pixels) || pixels->empty())
        return;

    uint64_t h = 14695981039346656037ull;
    h = (h ^ static_cast<uint64_t>(state.textureWidth)) * 1099511628211ull;
    h = (h ^ static_cast<uint64_t>(state.textureHeight)) * 1099511628211ull;
    const uint32_t *px = pixels->data();
    const size_t n = pixels->size();
    for (size_t i = 0; i < n; ++i)
        h = (h ^ px[i]) * 1099511628211ull;
    const uint64_t contentKey = h | 1ull;

    if (m_vramKeyToContentKey.size() > 8192u)
        m_vramKeyToContentKey.clear();
    m_vramKeyToContentKey[vramKey] = contentKey;
    cmd.textureKey = contentKey;
    if (m_uploadedTexKeys.find(contentKey) == m_uploadedTexKeys.end())
    {
        cmd.texturePixels = std::move(pixels);
        m_uploadedTexKeys.insert(contentKey);
    }
}

void GSGlBackend::Submit(const GSPrimitiveBatch &batch)
{
    GSGlCommand cmd{};
    cmd.vertices = batch.vertices;
    cmd.state = batch.state;

    switch (batch.state.prim.type)
    {
    case GS_PRIM_TRIANGLE:
    case GS_PRIM_TRISTRIP:
    case GS_PRIM_TRIFAN:
        if (batch.vertexCount < 3u || ShouldCullTriangle(batch))
            return;
        if (static const bool traceBig = std::getenv("PS2X_GL_TRACE_BIG_TRI") != nullptr; traceBig)
        {
            static uint64_t seenTris = 0u;
            static uint32_t logged = 0u;
            ++seenTris;
            if (seenTris > 5000u && logged < 30u)
            {
                const auto &ctx = batch.state.context;
                const int ofx = ctx.xyoffset.ofx >> 4;
                const int ofy = ctx.xyoffset.ofy >> 4;
                const auto &v0 = batch.vertices[0];
                const auto &v1 = batch.vertices[1];
                const auto &v2 = batch.vertices[2];
                const float minX = std::min({v0.x, v1.x, v2.x}) - ofx;
                const float maxX = std::max({v0.x, v1.x, v2.x}) - ofx;
                const float minY = std::min({v0.y, v1.y, v2.y}) - ofy;
                const float maxY = std::max({v0.y, v1.y, v2.y}) - ofy;
                const float dx = maxX - minX;
                const float dy = maxY - minY;
                const float maxZ = std::max({v0.z, v1.z, v2.z});
                if (minX <= 80.0f && maxX >= 80.0f && minY <= 60.0f && maxY >= 60.0f && maxZ > 5000.0f)
                {
                    ++logged;
                    std::fprintf(stderr,
                                 "[big-tri] fbp=%u zpsm=0x%x fst=%d tme=%d tbp0=%u tpsm=0x%x cbp=%u cpsm=0x%x span=(%.1f,%.1f) "
                                 "v0=(%.1f,%.1f,%.1f,%.4f) v1=(%.1f,%.1f,%.1f,%.4f) v2=(%.1f,%.1f,%.1f,%.4f)\n",
                                 ctx.frame.fbp, ctx.zbuf.psm, batch.state.prim.fst ? 1 : 0, batch.state.prim.tme ? 1 : 0,
                                 ctx.tex0.tbp0, ctx.tex0.psm, ctx.tex0.cbp, ctx.tex0.cpsm, dx, dy,
                                 v0.x - ofx, v0.y - ofy, v0.z, v0.q,
                                 v1.x - ofx, v1.y - ofy, v1.z, v1.q,
                                 v2.x - ofx, v2.y - ofy, v2.z, v2.q);
                }
            }
        }
        if (static const bool traceBad = std::getenv("PS2X_TRACE_BAD_TRI") != nullptr; traceBad)
        {
            static uint64_t seenPass = 0u;
            static uint32_t cTopLeft = 0u, cRoad = 0u, cPlayer = 0u;
            ++seenPass;
            if (seenPass > 5000u && (cTopLeft < 15u || cRoad < 15u || cPlayer < 10u))
            {
                const auto &ctx = batch.state.context;
                const int ofx = ctx.xyoffset.ofx >> 4;
                const int ofy = ctx.xyoffset.ofy >> 4;
                const auto &v0 = batch.vertices[0];
                const auto &v1 = batch.vertices[1];
                const auto &v2 = batch.vertices[2];
                const float minX = std::min({v0.x, v1.x, v2.x}) - ofx;
                const float maxX = std::max({v0.x, v1.x, v2.x}) - ofx;
                const float minY = std::min({v0.y, v1.y, v2.y}) - ofy;
                const float maxY = std::max({v0.y, v1.y, v2.y}) - ofy;
                const float dx = maxX - minX;
                const float dy = maxY - minY;
                const float maxZ = std::max({v0.z, v1.z, v2.z});
                const bool hitTopLeft = (cTopLeft < 15u) && ctx.frame.fbp == 70u && (minX <= 40.0f && maxX >= 40.0f && minY <= 40.0f && maxY >= 40.0f) && maxZ > 5000.0f;
                const bool hitTopLeft10 = (cRoad < 15u) && ctx.frame.fbp == 70u && (minX <= 10.0f && maxX >= 10.0f && minY <= 10.0f && maxY >= 10.0f) && maxZ > 2000.0f;
                const bool hitPlayer = (cPlayer < 10u) && (minX <= 320.0f && maxX >= 320.0f && minY <= 370.0f && maxY >= 370.0f) && maxZ > 5000.0f;
                const char *label = nullptr;
                if (hitTopLeft) { label = "topleft"; ++cTopLeft; }
                else if (hitTopLeft10) { label = "topleft10"; ++cRoad; }
                else if (hitPlayer) { label = "player"; ++cPlayer; }
                if (label)
                {
                    std::fprintf(stderr,
                                 "[pass-tri:%s] xgPC=0x%x fbp=%u of=(%d,%d) tme=%d fst=%d tbp0=%u tpsm=0x%x tw=%u th=%u cbp=%u cpsm=0x%x tfx=%u tcc=%u abe=%d alpha=0x%llx test=0x%llx span=(%.1f,%.1f)\n"
                                 "  v0=(%.1f,%.1f,%.1f,%.5f st=%.4f,%.4f rgba=%u,%u,%u,%u)\n"
                                 "  v1=(%.1f,%.1f,%.1f,%.5f st=%.4f,%.4f rgba=%u,%u,%u,%u)\n"
                                 "  v2=(%.1f,%.1f,%.1f,%.5f st=%.4f,%.4f rgba=%u,%u,%u,%u)\n",
                                 label, g_diagVu1XgkickPC,
                                 ctx.frame.fbp, ofx, ofy, batch.state.prim.tme ? 1 : 0, batch.state.prim.fst ? 1 : 0,
                                 ctx.tex0.tbp0, ctx.tex0.psm, ctx.tex0.tw, ctx.tex0.th,
                                 ctx.tex0.cbp, ctx.tex0.cpsm, ctx.tex0.tfx, ctx.tex0.tcc,
                                 batch.state.prim.abe ? 1 : 0,
                                 static_cast<unsigned long long>(ctx.alpha),
                                 static_cast<unsigned long long>(ctx.test),
                                 dx, dy,
                                 v0.x - ofx, v0.y - ofy, v0.z, v0.q, v0.s, v0.t, v0.r, v0.g, v0.b, v0.a,
                                 v1.x - ofx, v1.y - ofy, v1.z, v1.q, v1.s, v1.t, v1.r, v1.g, v1.b, v1.a,
                                 v2.x - ofx, v2.y - ofy, v2.z, v2.q, v2.s, v2.t, v2.r, v2.g, v2.b, v2.a);
                    std::fprintf(stderr, "  cmdList(%u):", g_diagLastCmdCount);
                    for (uint32_t ci = 0; ci < g_diagLastCmdCount && ci < 16u; ++ci)
                        std::fprintf(stderr, " %u", g_diagLastCmdList[ci]);
                    std::fprintf(stderr, "\n");
                }
            }
        }
        cmd.type = GSGlCommand::Type::Triangle;
        break;
    case GS_PRIM_SPRITE:
    {
        if (batch.vertexCount < 2u || ((batch.state.context.test >> 17) & 3u) == 0u)
            return;
        const auto &ctx = batch.state.context;
        const int spanX = std::abs(static_cast<int>(batch.vertices[1].x) - static_cast<int>(batch.vertices[0].x));
        const int spanY = std::abs(static_cast<int>(batch.vertices[1].y) - static_cast<int>(batch.vertices[0].y));
        if (!batch.state.prim.tme && !ctx.zbuf.zmask && spanX >= 512 && spanY >= 400)
            ps2GsNotifyFrameClear();
        cmd.type = GSGlCommand::Type::Sprite;
        break;
    }
    case GS_PRIM_LINE:
    case GS_PRIM_LINESTRIP:
        if (batch.vertexCount < 2u)
            return;
        cmd.type = GSGlCommand::Type::Line;
        break;
    case GS_PRIM_POINT:
        if (batch.vertexCount < 1u)
            return;
        cmd.type = GSGlCommand::Type::Point;
        break;
    default:
        return;
    }

    std::lock_guard<std::mutex> lock(m_queueMutex);
    AttachTexture(cmd, batch.state);
    m_pendingCommands.push_back(std::move(cmd));
}

void GSGlBackend::SubmitGpuBatch(const gsgpubatch::GpuVertexBatch &batch)
{
    if (batch.vertices.empty() || batch.indices.empty())
        return;
    const uint64_t test = batch.state.context.test;
    const bool zte = ((test >> 16) & 1u) != 0u;
    if (zte && ((test >> 17) & 3u) == 0u)
        return;

    GSGlCommand cmd{};
    cmd.type = GSGlCommand::Type::GpuVertexBatch;
    cmd.state = batch.state;
    cmd.gpuBatch = std::make_shared<gsgpubatch::GpuVertexBatch>(batch);

    std::lock_guard<std::mutex> lock(m_queueMutex);
    AttachTexture(cmd, batch.state);
    m_pendingCommands.push_back(std::move(cmd));
}

void GSGlBackend::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    m_cpu.LoadClut(tex0, texclut);
}

void GSGlBackend::BeginTransfer(const GSTransferCommand &command)
{
    static const bool traceBadTri = std::getenv("PS2X_TRACE_BAD_TRI") != nullptr;
    if (traceBadTri)
    {
        static uint32_t fboUploadLogs = 0u;
        const uint32_t dbp = command.bitbltbuf.dbp;
        if (fboUploadLogs < 20u &&
            (dbp == 8960u || dbp == 9216u || dbp == 9472u || dbp == 9728u || dbp == 11200u))
        {
            ++fboUploadLogs;
            std::fprintf(stderr,
                         "[vram-upload-fbo-addr] dbp=%u dbw=%u dpsm=0x%x rrw=%u rrh=%u\n",
                         dbp, command.bitbltbuf.dbw, command.bitbltbuf.dpsm,
                         command.trxreg.rrw, command.trxreg.rrh);
        }
    }
    m_cpu.BeginTransfer(command);
}

void GSGlBackend::UploadImage(const uint8_t *data, uint32_t sizeBytes)
{
    m_cpu.UploadImage(data, sizeBytes);
}

void GSGlBackend::Flush()
{
    m_cpu.Flush();
}

void GSGlBackend::TextureFlush()
{
    m_cpu.TextureFlush();
}

void GSGlBackend::Sync(GSSyncReason reason)
{
    m_cpu.Sync(reason);
}

bool GSGlBackend::ClearFramebuffer(const GSContext &context, uint32_t rgba)
{
    GSGlCommand cmd{};
    cmd.type = GSGlCommand::Type::Clear;
    cmd.state.context = context;
    cmd.clearRgba = rgba;

    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_pendingCommands.push_back(std::move(cmd));
    return true;
}

PresentationFrame GSGlBackend::Present(const GSPresentationRequest &request)
{
    std::vector<GSGlCommand> &commands = m_drainedCommands;
    commands.clear();
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        commands.swap(m_pendingCommands);
    }

    if (glad_glCreateShader == nullptr)
        return m_cpu.Present(request);

    if (!m_renderer)
        m_renderer = std::make_unique<GSGlRenderer>();

    bool didRender = false;
    std::vector<uint64_t> evictedKeys;
    PresentationFrame frame = m_renderer->ExecuteAndPresent(commands, request, didRender, evictedKeys);
    if (!evictedKeys.empty())
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        for (uint64_t k : evictedKeys)
            m_uploadedTexKeys.erase(k);
    }
    if (didRender)
        m_hasGlRender = true;

    if (!frame && !m_hasGlRender)
        return m_cpu.Present(request);

    return frame;
}

uint32_t GSGlBackend::ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes)
{
    return m_cpu.ConsumeLocalToHostBytes(dst, maxBytes);
}

uint32_t GSGlBackend::ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    return m_cpu.ReadVram(psm, base, bw, x, y);
}

void GSGlBackend::WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    m_cpu.WriteVram(psm, base, bw, x, y, value);
}

void GSGlBackend::SnapshotVram(std::vector<uint8_t> &out) const
{
    m_cpu.SnapshotVram(out);
}

GSTransferSnapshot GSGlBackend::GetTransferSnapshot() const
{
    return m_cpu.GetTransferSnapshot();
}
