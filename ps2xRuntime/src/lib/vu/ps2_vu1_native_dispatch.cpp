#include "runtime/ps2_vu1_native.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_gpu_vertex_batch.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

namespace
{
    using Cycles = std::optional<uint32_t> (*)(const VU1State &, const uint8_t *, uint32_t);
    using Command = void (*)(VU1State &, uint8_t *, uint32_t);

    using KickingCommand = void (*)(VU1State &, uint8_t *, uint32_t, vu1native::PacketKicker &);

    // One of `run` and `kicking` is set; `exitPc` is where the guest goes on.
    struct NativeCommand
    {
        uint32_t pc;
        Cycles cycles;
        Command run;
        KickingCommand kicking = nullptr;
        uint32_t exitPc = vu1native::kDispatcherPc;
    };

    constexpr NativeCommand kCommands[] = {
        {vu1native::kTransformEntryPc, vu1native::transformCycles, vu1native::transformVertices},
        {vu1native::kEmitEntryPc, vu1native::emitCycles, nullptr, vu1native::emitTriangles},
        {vu1native::kCullEntryPc, vu1native::cullCycles, vu1native::cullBackFaces},
        {vu1native::kFogEntryPc, vu1native::fogCycles, vu1native::fogVertices},
        {vu1native::kClampEntryPc, vu1native::clampCycles, vu1native::clampColours},
        {vu1native::kLightEntryPc, vu1native::lightCycles, vu1native::lightVertices},
        {vu1native::kOffsetUnpackEntryPc, vu1native::unpackCycles, vu1native::unpackOffsetVertices},
        {vu1native::kScaleUnpackEntryPc, vu1native::unpackCycles, vu1native::unpackScaledVertices},
        {vu1native::kNormalEntryPc, vu1native::normalCycles, vu1native::computeFaceNormals},
        {vu1native::kDetailEntryPc, vu1native::detailCycles, nullptr, vu1native::detailPass,
         vu1native::kEmitEntryPc},
        {vu1native::kScrollEntryPc, vu1native::scrollCycles, nullptr, vu1native::scrollPass,
         vu1native::kEmitEntryPc},
        {vu1native::kRetaggedEmitEntryPc, vu1native::retaggedEmitCycles, nullptr, vu1native::emitRetagged},
    };

    // Proof that the native path really ran when the oracle reports no diff.
    void noteBatch(const NativeCommand &command)
    {
        static uint64_t batches[std::size(kCommands)] = {};
        uint64_t &count = batches[&command - kCommands];
        if ((++count & 0xFFFFu) == 1u)
            std::fprintf(stderr, "[vu1-native] pc=0x%04x batches=%llu\n", command.pc,
                         static_cast<unsigned long long>(count));
    }

    void noteStream(uint32_t pc)
    {
        static uint64_t batches[32] = {};
        uint64_t &count = batches[(pc >> 3) % 32u];
        if ((++count & 0xFFFFu) == 1u)
            std::fprintf(stderr, "[vu1-native] stream pc=0x%04x batches=%llu\n", pc,
                         static_cast<unsigned long long>(count));
    }

    int32_t readHeaderInt(const uint8_t *vuData, uint32_t dataSize, int32_t qwordIdx, uint32_t lane)
    {
        const uint32_t off = (static_cast<uint32_t>(qwordIdx) * 16u) & (dataSize - 1u);
        uint32_t word = 0u;
        std::memcpy(&word, vuData + off + lane * 4u, sizeof(word));
        return static_cast<int16_t>(word & 0xFFFFu);
    }

    void readQwordFloats(const uint8_t *vuData, uint32_t dataSize, int32_t qwordIdx, float (&dst)[4])
    {
        const uint32_t off = (static_cast<uint32_t>(qwordIdx) * 16u) & (dataSize - 1u);
        std::memcpy(dst, vuData + off, 16u);
    }

    std::optional<uint32_t> gifPacketBytes(const uint8_t *vuData, uint32_t dataSize, int32_t qwordAddress)
    {
        const uint32_t start = static_cast<uint32_t>(qwordAddress) * 16u;
        uint32_t offset = 0u;
        while (qwordAddress >= 0 && start + offset + 16u <= dataSize && offset < 4096u)
        {
            uint64_t tag = 0u;
            std::memcpy(&tag, vuData + start + offset, sizeof(tag));
            const uint64_t loops = tag & 0x7FFFu, format = (tag >> 58) & 3u;
            const uint64_t registers = ((tag >> 60) & 0xFu) != 0u ? (tag >> 60) & 0xFu : 16u;
            if (format == 3u)
                return std::nullopt;
            const uint64_t body = format == 0u ? loops * registers * 16u
                                  : format == 1u ? ((loops * registers + 1u) & ~1ull) * 8u
                                                 : loops * 16u;
            const uint64_t end = offset + 16u + body;
            if (end > 4096u || start + end > dataSize)
                return std::nullopt;
            if (((tag >> 15) & 1u) != 0u)
                return static_cast<uint32_t>(end);
            offset = static_cast<uint32_t>(end);
        }
        return std::nullopt;
    }

    uint64_t g_gpuBatches = 0u;
    uint64_t g_gpuVerts = 0u;
    uint64_t g_gpuTris = 0u;
    uint64_t g_gpuMaterializations = 0u;
}

// Whole packet at once: the guest copies it over later cycles, but nothing
// can write the buffer before the next kick, which waits for this one.
void VU1Interpreter::kickWholePacket(uint32_t qword, uint32_t bytes)
{
    while (m_xgkick.active)
        advanceOneCycle();
    startXgkick(qword);
    const uint32_t source = qword * 16u;
    if (!m_xgkick.active || source + bytes > m_activeVuDataSize)
        return;
    std::memcpy(m_xgkick.packet.data(), m_activeVuData + source, bytes);
    m_xgkick.totalBytes = m_xgkick.copiedBytes = bytes;
    finishXgkick();
}

bool VU1Interpreter::runNativeCommandForTest(uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory)
{
    m_activeVuData = vuData;
    m_activeVuDataSize = dataSize;
    m_activeGs = &gs;
    m_activeMemory = memory;
    const RunContext context{0u, vuData, dataSize, gs, memory, m_cycle + 1000000u, false, nullptr};
    return runNativeCommand(context);
}

void VU1Interpreter::materializePendingGpuBatch(const RunContext &context)
{
    if (!m_pendingGpuBatch.active)
        return;
    ++g_gpuMaterializations;
    m_pendingGpuBatch.active = false;
    const int32_t savedVi1 = m_state.vi[1];
    m_state.vi[1] = m_pendingGpuBatch.top;
    std::memcpy(m_state.vf[1], m_pendingGpuBatch.vf1, 16u);
    std::memcpy(m_state.vf[2], m_pendingGpuBatch.vf2, 16u);
    std::memcpy(m_state.vf[3], m_pendingGpuBatch.vf3, 16u);
    std::memcpy(m_state.vf[4], m_pendingGpuBatch.vf4, 16u);
    vu1native::transformVertices(m_state, context.vuData, context.dataSize);
    if ((m_pendingGpuBatch.flags & gsgpubatch::kFlagFog) != 0u)
        vu1native::fogVertices(m_state, context.vuData, context.dataSize);
    if ((m_pendingGpuBatch.flags & gsgpubatch::kFlagLight) != 0u)
    {
        for (int i = 0; i < 3; ++i)
        {
            std::memcpy(m_state.vf[5 + i], m_pendingGpuBatch.lightDir[i], 16u);
            std::memcpy(m_state.vf[9 + i], m_pendingGpuBatch.lightCol[i], 16u);
        }
        std::memcpy(m_state.vf[12], m_pendingGpuBatch.ambient, 16u);
        vu1native::lightVertices(m_state, context.vuData, context.dataSize);
    }
    if ((m_pendingGpuBatch.flags & gsgpubatch::kFlagClamp) != 0u)
        vu1native::clampColours(m_state, context.vuData, context.dataSize);
    m_state.vi[1] = savedVi1;
}

bool VU1Interpreter::runNativeCommand(const RunContext &context)
{
    // Unread sticky status is the one thing the native code does not rebuild.
    if (!m_skipUnreadFlags || !m_lazyFlags)
        return false;

    if (m_gpuVertices)
    {
        if (m_state.pc == vu1native::kTransformEntryPc)
        {
            const auto pairs = vu1native::transformCycles(m_state, context.vuData, context.dataSize);
            if (pairs && m_cycle + *pairs + 8u < context.budgetEnd)
            {
                advanceQuietTo(m_cycle + *pairs);
                m_pendingGpuBatch = {};
                m_pendingGpuBatch.active = true;
                m_pendingGpuBatch.uvScale = 1.0f;
                m_pendingGpuBatch.top = m_state.vi[1];
                m_pendingGpuBatch.vertexCount = readHeaderInt(context.vuData, context.dataSize, m_state.vi[1] + 2, 2u);
                std::memcpy(m_pendingGpuBatch.vf1, m_state.vf[1], 16u);
                std::memcpy(m_pendingGpuBatch.vf2, m_state.vf[2], 16u);
                std::memcpy(m_pendingGpuBatch.vf3, m_state.vf[3], 16u);
                std::memcpy(m_pendingGpuBatch.vf4, m_state.vf[4], 16u);
                readQwordFloats(context.vuData, context.dataSize, 38, m_pendingGpuBatch.colourScale);
                m_state.pc = vu1native::kDispatcherPc;
                return true;
            }
        }
        else if (m_pendingGpuBatch.active && m_state.pc == vu1native::kFogEntryPc)
        {
            const auto pairs = vu1native::fogCycles(m_state, context.vuData, context.dataSize);
            if (pairs && m_cycle + *pairs + 8u < context.budgetEnd)
            {
                advanceQuietTo(m_cycle + *pairs);
                readQwordFloats(context.vuData, context.dataSize, 28, m_pendingGpuBatch.fogPoint);
                readQwordFloats(context.vuData, context.dataSize, 29, m_pendingGpuBatch.fogScale);
                m_pendingGpuBatch.flags |= gsgpubatch::kFlagFog;
                m_state.pc = vu1native::kDispatcherPc;
                return true;
            }
        }
        else if (m_pendingGpuBatch.active && m_state.pc == vu1native::kLightEntryPc)
        {
            const auto pairs = vu1native::lightCycles(m_state, context.vuData, context.dataSize);
            if (pairs && m_cycle + *pairs + 8u < context.budgetEnd)
            {
                advanceQuietTo(m_cycle + *pairs);
                float q27[4]{};
                readQwordFloats(context.vuData, context.dataSize, 27, q27);
                m_pendingGpuBatch.lightIntensity = q27[1];
                for (int i = 0; i < 3; ++i)
                {
                    std::memcpy(m_pendingGpuBatch.lightDir[i], m_state.vf[5 + i], 16u);
                    std::memcpy(m_pendingGpuBatch.lightCol[i], m_state.vf[9 + i], 16u);
                }
                std::memcpy(m_pendingGpuBatch.ambient, m_state.vf[12], 16u);
                m_pendingGpuBatch.flags |= gsgpubatch::kFlagLight;
                m_state.pc = vu1native::kDispatcherPc;
                return true;
            }
        }
        else if (m_pendingGpuBatch.active && m_state.pc == vu1native::kClampEntryPc)
        {
            const auto pairs = vu1native::clampCycles(m_state, context.vuData, context.dataSize);
            if (pairs && m_cycle + *pairs + 8u < context.budgetEnd)
            {
                advanceQuietTo(m_cycle + *pairs);
                m_pendingGpuBatch.flags |= gsgpubatch::kFlagClamp;
                m_state.pc = vu1native::kDispatcherPc;
                return true;
            }
        }
        else if (m_pendingGpuBatch.active && m_gpuPasses && m_state.pc == vu1native::kDetailEntryPc)
        {
            const auto pairs = vu1native::detailCycles(m_state, context.vuData, context.dataSize);
            if (pairs && m_cycle + *pairs + 8u < context.budgetEnd)
            {
                const int32_t recQ = static_cast<int16_t>(m_state.vi[14] + 340);
                const auto stateBytes = gifPacketBytes(context.vuData, context.dataSize, recQ + 6);
                if (stateBytes)
                {
                    while (m_xgkick.active)
                        advanceOneCycle();
                    advanceQuietTo(m_cycle + *pairs);
                    const int32_t step = readHeaderInt(context.vuData, context.dataSize, recQ, 3u);
                    m_state.vi[14] = static_cast<int16_t>(m_state.vi[14] + step);
                    readQwordFloats(context.vuData, context.dataSize, recQ + 0, m_pendingGpuBatch.detailRef);
                    readQwordFloats(context.vuData, context.dataSize, recQ + 1, m_pendingGpuBatch.detailDirAlpha);
                    for (int r = 0; r < 4; ++r)
                        readQwordFloats(context.vuData, context.dataSize, recQ + 2 + r, m_pendingGpuBatch.detailProj[r]);
                    kickWholePacket(static_cast<uint32_t>(recQ + 6), *stateBytes);
                    m_pendingGpuBatch.flags = (m_pendingGpuBatch.flags & ~gsgpubatch::kFlagScroll) | gsgpubatch::kFlagDetail;
                    m_pendingGpuBatch.uvScale = 1.0f;
                    m_state.pc = vu1native::kEmitEntryPc;
                    return true;
                }
            }
        }
        else if (m_pendingGpuBatch.active && m_gpuPasses && m_state.pc == vu1native::kScrollEntryPc)
        {
            const auto pairs = vu1native::scrollCycles(m_state, context.vuData, context.dataSize);
            if (pairs && m_cycle + *pairs + 8u < context.budgetEnd)
            {
                while (m_xgkick.active)
                    advanceOneCycle();
                advanceQuietTo(m_cycle + *pairs);
                int32_t left = 1;
                while (left != 0)
                {
                    left = readHeaderInt(context.vuData, context.dataSize, 339 + m_state.vi[14], 2u) - 1;
                    const int32_t recQ = static_cast<int16_t>(m_state.vi[14] + 340);
                    m_state.vi[14] = static_cast<int16_t>(m_state.vi[14] + 9);
                    const auto stateBytes = gifPacketBytes(context.vuData, context.dataSize, recQ);
                    if (stateBytes)
                        kickWholePacket(static_cast<uint32_t>(recQ), *stateBytes);
                    float scaleQ[4]{};
                    readQwordFloats(context.vuData, context.dataSize, recQ + 8, scaleQ);
                    m_pendingGpuBatch.uvScale *= scaleQ[0];
                }
                m_pendingGpuBatch.flags |= gsgpubatch::kFlagScroll;
                m_state.pc = vu1native::kEmitEntryPc;
                return true;
            }
        }
        else if (m_pendingGpuBatch.active && (m_state.pc == vu1native::kEmitEntryPc ||
                                              m_state.pc == vu1native::kRetaggedEmitEntryPc))
        {
            // op62 is op38 with the GIF tag taken from the shared qword 26.
            const bool retagged = m_state.pc == vu1native::kRetaggedEmitEntryPc;
            const auto pairs = retagged
                                   ? vu1native::retaggedEmitCycles(m_state, context.vuData, context.dataSize)
                                   : vu1native::emitCycles(m_state, context.vuData, context.dataSize);
            if (pairs && m_cycle + *pairs + 8u < context.budgetEnd &&
                m_pendingGpuBatch.vertexCount > 0 &&
                static_cast<uint32_t>(m_pendingGpuBatch.vertexCount) <= gsgpubatch::kMaxVertices)
            {
                while (m_xgkick.active)
                    advanceOneCycle();
                advanceQuietTo(m_cycle + *pairs);

                gsgpubatch::GpuVertexBatch batch{};
                auto &u = batch.uniforms;
                std::memcpy(u.mvp[0], m_pendingGpuBatch.vf1, 16u);
                std::memcpy(u.mvp[1], m_pendingGpuBatch.vf2, 16u);
                std::memcpy(u.mvp[2], m_pendingGpuBatch.vf3, 16u);
                std::memcpy(u.mvp[3], m_pendingGpuBatch.vf4, 16u);
                std::memcpy(u.colourScale, m_pendingGpuBatch.colourScale, 16u);
                readQwordFloats(context.vuData, context.dataSize, 327, u.emitColourScale);
                std::memcpy(u.fogPoint, m_pendingGpuBatch.fogPoint, 16u);
                std::memcpy(u.fogScale, m_pendingGpuBatch.fogScale, 16u);
                for (int i = 0; i < 3; ++i)
                {
                    std::memcpy(u.lightDir[i], m_pendingGpuBatch.lightDir[i], 16u);
                    for (int ch = 0; ch < 3; ++ch)
                        u.lightCol[i][ch] = m_pendingGpuBatch.lightCol[i][ch] *
                                            m_pendingGpuBatch.lightIntensity * u.colourScale[ch];
                    u.lightCol[i][3] = m_pendingGpuBatch.lightCol[i][3];
                }
                for (int ch = 0; ch < 3; ++ch)
                    u.ambient[ch] = m_pendingGpuBatch.ambient[ch] * u.colourScale[ch];
                u.ambient[3] = m_pendingGpuBatch.ambient[3];
                std::memcpy(u.detailRef, m_pendingGpuBatch.detailRef, 16u);
                std::memcpy(u.detailDirAlpha, m_pendingGpuBatch.detailDirAlpha, 16u);
                for (int r = 0; r < 4; ++r)
                    std::memcpy(u.detailProj[r], m_pendingGpuBatch.detailProj[r], 16u);
                u.uvScale[0] = m_pendingGpuBatch.uvScale;
                u.flags = m_pendingGpuBatch.flags;

                const int32_t top = m_pendingGpuBatch.top;
                uint64_t tagLo = 0u;
                const int32_t tagQword = retagged ? 26 : top + 1;
                const uint32_t tagOff = (static_cast<uint32_t>(tagQword) * 16u) & (context.dataSize - 1u);
                std::memcpy(&tagLo, context.vuData + tagOff, sizeof(tagLo));
                u.primReg = (((tagLo >> 46) & 1u) != 0u)
                                ? ((1u << 31) | static_cast<uint32_t>((tagLo >> 47) & 0x7FFu))
                                : 0u;

                batch.vertices.resize(static_cast<size_t>(m_pendingGpuBatch.vertexCount));
                for (int32_t vi = 0; vi < m_pendingGpuBatch.vertexCount; ++vi)
                {
                    const int32_t baseQ = top + 4 + vi * 3;
                    const uint32_t q0Off = (static_cast<uint32_t>(baseQ) * 16u) & (context.dataSize - 1u);
                    const uint32_t q1Off = (static_cast<uint32_t>(baseQ + 1) * 16u) & (context.dataSize - 1u);
                    const uint32_t q2Off = (static_cast<uint32_t>(baseQ + 2) * 16u) & (context.dataSize - 1u);
                    std::memcpy(&batch.vertices[static_cast<size_t>(vi)].pos[0], context.vuData + q0Off, 16u);
                    std::memcpy(&batch.vertices[static_cast<size_t>(vi)].uv[0], context.vuData + q1Off, 16u);
                    std::memcpy(&batch.vertices[static_cast<size_t>(vi)].rgba[0], context.vuData + q2Off, 16u);
                }

                const int32_t listOff = readHeaderInt(context.vuData, context.dataSize, top + 2, 0u);
                const int32_t triCount = readHeaderInt(context.vuData, context.dataSize, top + 2, 3u);
                bool validIndices = true;
                for (int32_t ti = 0; ti < triCount; ++ti)
                {
                    const int32_t entryQ = top + listOff + ti * 2;
                    if ((readHeaderInt(context.vuData, context.dataSize, entryQ, 3u) & 1) == 0)
                        continue;
                    for (uint32_t corner = 0u; corner < 3u; ++corner)
                    {
                        const int32_t scaledIdx = readHeaderInt(context.vuData, context.dataSize, entryQ, corner);
                        if (scaledIdx < 0 || (scaledIdx % 3) != 0 ||
                            (scaledIdx / 3) >= m_pendingGpuBatch.vertexCount)
                        {
                            validIndices = false;
                            break;
                        }
                        batch.indices.push_back(static_cast<uint16_t>(scaledIdx / 3));
                    }
                    if (!validIndices)
                        break;
                }

                if (validIndices)
                {
                    if (!batch.indices.empty())
                    {
                        std::vector<uint8_t> packet;
                        gsgpubatch::encodePacket(batch, packet);
                        if (m_packetSink != nullptr)
                            m_packetSink->push_back(packet);
                        if (m_submitPackets)
                        {
                            if (m_activeMemory != nullptr)
                                m_activeMemory->submitGifPacket(GifPathId::Path1, packet.data(),
                                                                static_cast<uint32_t>(packet.size()));
                            else if (m_activeGs != nullptr)
                                m_activeGs->processGIFPacket(packet.data(), static_cast<uint32_t>(packet.size()));
                        }
                        ++g_gpuBatches;
                        g_gpuVerts += batch.vertices.size();
                        g_gpuTris += batch.indices.size() / 3u;
                        static const bool traceGpuVerts = std::getenv("PS2X_TRACE_GPU_VERTICES") != nullptr;
                        if (traceGpuVerts && (g_gpuBatches == 1u || (g_gpuBatches & 0xFFFu) == 0u))
                        {
                            std::fprintf(stderr,
                                         "[vu1-gpu] batches=%llu verts=%llu tris=%llu materializations=%llu\n",
                                         static_cast<unsigned long long>(g_gpuBatches),
                                         static_cast<unsigned long long>(g_gpuVerts),
                                         static_cast<unsigned long long>(g_gpuTris),
                                         static_cast<unsigned long long>(g_gpuMaterializations));
                        }
                    }
                    m_state.pc = vu1native::kDispatcherPc;
                    return true;
                }
            }
        }
    }

    if (m_pendingGpuBatch.active)
        materializePendingGpuBatch(context);

    // Stream commands: an optional XGKICK, then a loop of the commands below.
    if (const vu1native::StreamCommand *stream = vu1native::findStreamCommand(m_state.pc))
    {
        const std::optional<uint32_t> count =
            vu1native::streamCycles(*stream, m_state, context.vuData, context.dataSize);
        if (!count || m_cycle + *count + 8u >= context.budgetEnd)
            return false;
        if (stream->kickQword >= 0)
        {
            while (m_xgkick.active)
                advanceOneCycle();
            startXgkick(static_cast<uint32_t>(stream->kickQword));
        }
        advanceQuietTo(m_cycle + *count);
        vu1native::runStream(*stream, m_state, context.vuData, context.dataSize);
        noteStream(stream->pc);
        m_state.pc = vu1native::kDispatcherPc;
        return true;
    }
    const NativeCommand *command = std::find_if(std::begin(kCommands), std::end(kCommands),
                                                [&](const NativeCommand &c) { return c.pc == m_state.pc; });
    if (command == std::end(kCommands))
        return false;
    const std::optional<uint32_t> pairs = command->cycles(m_state, context.vuData, context.dataSize);
    if (!pairs || m_cycle + *pairs + 8u >= context.budgetEnd)
        return false;
    // Pending stores, flags and PATH1 qwords land first, as they would. The
    // kicking commands spend their own cycles waiting for PATH1.
    advanceQuietTo(m_cycle + (command->run != nullptr ? *pairs : 4u));
    if (command->run != nullptr)
    {
        command->run(m_state, context.vuData, context.dataSize);
    }
    else
    {
        struct InterpreterKicker final : vu1native::PacketKicker
        {
            explicit InterpreterKicker(VU1Interpreter &owner) : vu(owner) {}
            void kick(uint32_t qword, uint32_t bytes) override { vu.kickWholePacket(qword, bytes); }
            VU1Interpreter &vu;
        } kicker(*this);
        command->kicking(m_state, context.vuData, context.dataSize, kicker);
    }
    noteBatch(*command);
    m_state.pc = command->exitPc;
    return true;
}
