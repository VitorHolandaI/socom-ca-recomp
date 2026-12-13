// Based on Blackline Interactive implementation
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vif1_stall_scan.h"
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <functional>

extern uint32_t g_diagGifPath;

using Vu0VifMscalFn = std::function<void(uint32_t startPC, uint32_t itop)>;
using Vu0VifMscntFn = std::function<void(uint32_t itop)>;
static Vu0VifMscalFn s_vu0MscalCallback;
static Vu0VifMscntFn s_vu0MscntCallback;

void ps2Vif0SetCallbacks(Vu0VifMscalFn onMscal, Vu0VifMscntFn onMscnt)
{
    s_vu0MscalCallback = std::move(onMscal);
    s_vu0MscntCallback = std::move(onMscnt);
}

namespace
{
    constexpr uint8_t kGifFmtImage = 2u;

    uint32_t pendingGifImageQwc(const uint8_t *data, uint32_t sizeBytes)
    {
        if (!data || sizeBytes < 16u)
            return 0u;

        uint32_t offset = 0u;
        while (offset + 16u <= sizeBytes)
        {
            uint64_t tagLo = 0u;
            std::memcpy(&tagLo, data + offset, sizeof(tagLo));
            offset += 16u;

            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;

            uint64_t payloadBytes = 0u;
            if (flg == 0u) // PACKED
            {
                payloadBytes = static_cast<uint64_t>(nloop) * nreg * 16ull;
            }
            else if (flg == 1u) // REGLIST, padded to a quadword
            {
                payloadBytes = static_cast<uint64_t>(nloop) * nreg * 8ull;
                payloadBytes = (payloadBytes + 15ull) & ~15ull;
            }
            else if (flg == kGifFmtImage)
            {
                payloadBytes = static_cast<uint64_t>(nloop) * 16ull;
                const uint64_t availableBytes = sizeBytes - offset;
                if (payloadBytes > availableBytes)
                {
                    return static_cast<uint32_t>((payloadBytes - availableBytes) / 16ull);
                }
            }
            else
            {
                return 0u;
            }

            if (payloadBytes > static_cast<uint64_t>(sizeBytes - offset))
                return 0u;
            offset += static_cast<uint32_t>(payloadBytes);
        }

        return 0u;
    }
}

void PS2Memory::processVIF0Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF0Data(m_rdram + srcPhys, sizeBytes);
}

void PS2Memory::processVIF0Data(const uint8_t *data, uint32_t sizeBytes)
{
    if (sizeBytes == 0u)
        return;

    uint32_t pos = 0;
    while (pos + 4 <= sizeBytes)
    {
        uint32_t cmd = 0u;
        std::memcpy(&cmd, data + pos, sizeof(cmd));
        pos += 4u;

        const uint8_t opcode = static_cast<uint8_t>((cmd >> 24) & 0x7Fu);
        const uint16_t imm = static_cast<uint16_t>(cmd & 0xFFFFu);
        const uint8_t num = static_cast<uint8_t>((cmd >> 16) & 0xFFu);
        const bool irq = (cmd & 0x80000000u) != 0u;

        vif0_regs.code = cmd;
        vif0_regs.num = num;
        if (irq)
            vif0_regs.stat |= (1u << 11);

        if (opcode == VIF_NOP)
        {
            continue;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif0_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            vif0_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif0_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif0_regs.mark = imm;
            vif0_regs.stat |= (1u << 6);
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4u > sizeBytes)
                break;
            std::memcpy(&vif0_regs.mask, data + pos, sizeof(vif0_regs.mask));
            pos += 4u;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.row, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.col, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF)
        {
            const uint32_t startPC = static_cast<uint32_t>(imm) * 8u;
            const uint32_t runItop = vif0_regs.itops & 0x3FFu;
            vif0_regs.itop = runItop;
            if (s_vu0MscalCallback)
                s_vu0MscalCallback(startPC, runItop);
            continue;
        }
        else if (opcode == VIF_MSCNT)
        {
            const uint32_t runItop = vif0_regs.itops & 0x3FFu;
            vif0_regs.itop = runItop;
            if (s_vu0MscntCallback)
                s_vu0MscntCallback(runItop);
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            const uint32_t destAddr = static_cast<uint32_t>(imm & 0x1FFu) * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            uint32_t copyBytes = 0u;
            if (m_vu0Code && destAddr < PS2_VU0_CODE_SIZE && mpgBytes > 0u)
            {
                copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU0_CODE_SIZE)
                    copyBytes = PS2_VU0_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu0Code + destAddr, data + pos, copyBytes);
                    markVU0CodeModified();
                }
            }

            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if ((opcode & 0x60u) == 0x60u)
        {
            const uint8_t vn = static_cast<uint8_t>((opcode >> 2) & 0x3u);
            const uint8_t vl = static_cast<uint8_t>(opcode & 0x3u);
            const int components = static_cast<int>(vn) + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3u) ? 4 : 16;
                break;
            default:
                break;
            }
            const int bitsPerVector = (vl == 3u && vn == 3u) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = static_cast<uint32_t>((bitsPerVector + 7) / 8);
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            uint32_t cl = vif0_regs.cycle & 0xFFu;
            uint32_t wl = (vif0_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;
            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }
            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3u) & ~3u;

            if (m_vu0Data && pos + totalBytes <= sizeBytes)
            {
                uint32_t vuAddr = static_cast<uint32_t>(imm & 0x3FFu);
                if ((imm & 0x8000u) != 0u)
                    vuAddr = (vuAddr + (vif0_regs.tops & 0x3FFu)) & 0x3FFu;
                const bool zeroExtend = (imm & 0x4000u) != 0u;

            if (totalBytes > 0u && pos + totalBytes > sizeBytes)
            {
                static const bool traceBadTri = std::getenv("PS2X_TRACE_BAD_TRI") != nullptr;
                static uint32_t splitUnpackLogs = 0u;
                if (traceBadTri && splitUnpackLogs < 20u)
                {
                    ++splitUnpackLogs;
                    std::fprintf(stderr,
                                 "[vif1-split-unpack] op=0x%02x imm=0x%04x num=%u pos=%u totalBytes=%u sizeBytes=%u\n",
                                 opcode, imm, num, pos, totalBytes, sizeBytes);
                }
            }
                const uint8_t *srcBase = data + pos;
                uint32_t srcIndex = 0u;
                auto extend16 = [&](uint16_t raw) -> uint32_t
                {
                    if (zeroExtend)
                        return static_cast<uint32_t>(raw);
                    return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(raw)));
                };
                auto extend8 = [&](uint8_t raw) -> uint32_t
                {
                    if (zeroExtend)
                        return static_cast<uint32_t>(raw);
                    return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
                };
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);
                    uint32_t destVec = (cl >= wl) ? ((vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu)
                                                  : ((vuAddr + writeIndex) & 0x3FFu);
                    const uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU0_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }
                    if (!sourceAvailable || srcIndex >= sourceVectorCount)
                        continue;
                    const uint8_t *srcVec = srcBase + srcIndex * bytesPerVector;
                    ++srcIndex;
                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu0Data + destOff, sizeof(lanes));
                    const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                    if (vl == 0u)
                    {
                        if (components == 1)
                        {
                            uint32_t scalar = 0u;
                            std::memcpy(&scalar, srcVec, sizeof(scalar));
                            lanes[0] = lanes[1] = lanes[2] = lanes[3] = scalar;
                        }
                        else
                        {
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint32_t scalar = 0u;
                                std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                                lanes[c] = scalar;
                            }
                        }
                    }
                    else if (vl == 1u)
                    {
                        if (components == 1)
                        {
                            uint16_t raw = 0u;
                            std::memcpy(&raw, srcVec, sizeof(raw));
                            const uint32_t scalar = extend16(raw);
                            lanes[0] = lanes[1] = lanes[2] = lanes[3] = scalar;
                        }
                        else
                        {
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint16_t raw = 0u;
                                std::memcpy(&raw, srcVec + c * 2u, sizeof(raw));
                                lanes[c] = extend16(raw);
                            }
                        }
                    }
                    else if (vl == 2u)
                    {
                        if (components == 1)
                        {
                            const uint32_t scalar = extend8(srcVec[0]);
                            lanes[0] = lanes[1] = lanes[2] = lanes[3] = scalar;
                        }
                        else
                        {
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                lanes[c] = extend8(srcVec[c]);
                            }
                        }
                    }
                    else if (vl == 3u && vn == 3u)
                    {
                        uint16_t packed = 0u;
                        std::memcpy(&packed, srcVec, sizeof(packed));
                        lanes[0] = packed & 0x1Fu;
                        lanes[1] = (packed >> 5) & 0x1Fu;
                        lanes[2] = (packed >> 10) & 0x1Fu;
                        lanes[3] = (packed >> 15) & 0x01u;
                    }
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(m_vu0Data + destOff), _mm_loadu_si128(reinterpret_cast<const __m128i *>(lanes)));
                }
            }
            pos += totalBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else
        {
            break;
        }
    }
}

void PS2Memory::processVIF1Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF1Data(m_rdram + srcPhys, sizeBytes);
}

static std::vector<uint8_t> s_vif1DirectBuffer;
static std::vector<uint8_t> s_vif1StalledTail;

void ps2Vif1ResetStalledTail()
{
    s_vif1StalledTail.clear();
    s_vif1DirectBuffer.clear();
}

size_t ps2Vif1StalledTailSize()
{
    return s_vif1StalledTail.size();
}

void ps2Vif1ClearStalledState()
{
    ps2Vif1ResetStalledTail();
}

void ps2Vif1DrainStalledTail(PS2Memory &mem)
{
    if (s_vif1StalledTail.empty())
        return;
    std::vector<uint8_t> pending;
    pending.swap(s_vif1StalledTail);
    mem.processVIF1Data(pending.data(), static_cast<uint32_t>(pending.size()));
}

void ps2Vif1AppendStalledTail(const uint8_t *data, uint32_t sizeBytes)
{
    s_vif1StalledTail.insert(s_vif1StalledTail.end(), data, data + sizeBytes);
}

void PS2Memory::processVIF1Data(const uint8_t *data, uint32_t sizeBytes)
{
    if (sizeBytes == 0u)
        return;
    if (vif1Stalled())
    {
        ps2Vif1AppendStalledTail(data, sizeBytes);
        return;
    }
    if (vu1ThreadActive())
    {
        queueVif1Block(data, sizeBytes);
        return;
    }

    std::optional<uint32_t> predictedStall;
    if (vif1ScanCheckEnabled())
    {
        Vif1ScanState scan{vif1_regs.cycle, m_vif1PendingPath2ImageQwc};
        predictedStall = scanVif1Block(scan, data, sizeBytes);
    }
    const std::optional<uint32_t> stall = executeVif1Block(data, sizeBytes);
    if (vif1ScanCheckEnabled())
        reportVif1Scan(predictedStall, stall);
    if (!stall)
        return;
    queueCompletedDmacCause(0x80000000u | 5u); // INTC_VIF1
    ps2Vif1AppendStalledTail(data + *stall, sizeBytes - *stall);
    static const bool traceGifChain = std::getenv("PS2X_TRACE_GIFCHAIN") != nullptr;
    static uint32_t vif1IrqLogs = 0u;
    if (traceGifChain && vif1IrqLogs++ < 32u)
        std::fprintf(stderr, "[vif1:irq] rem=%u\n", sizeBytes - *stall);
}

std::optional<uint32_t> PS2Memory::executeVif1Block(const uint8_t *data, uint32_t sizeBytes)
{
    if (m_vif1PendingPath2ImageQwc == 0u && !s_vif1DirectBuffer.empty())
        s_vif1DirectBuffer.clear();

    uint32_t pos = 0;
    while (pos + 4 <= sizeBytes)
    {
        if (m_vif1PendingPath2ImageQwc != 0u)
        {
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            if (availableQw == 0u)
            {
                break;
            }

            const uint32_t chunkQw = std::min<uint32_t>(m_vif1PendingPath2ImageQwc, availableQw);
            s_vif1DirectBuffer.insert(s_vif1DirectBuffer.end(),
                                      data + pos,
                                      data + pos + static_cast<size_t>(chunkQw) * 16u);

            pos += chunkQw * 16u;
            m_vif1PendingPath2ImageQwc -= chunkQw;
            if (m_vif1PendingPath2ImageQwc == 0u)
            {
                g_diagGifPath = 2u;
                submitGifPacket(GifPathId::Path2,
                                s_vif1DirectBuffer.data(),
                                static_cast<uint32_t>(s_vif1DirectBuffer.size()),
                                true,
                                m_vif1PendingPath2DirectHl);
                s_vif1DirectBuffer.clear();
                m_vif1PendingPath2DirectHl = false;
            }
            continue;
        }

        uint32_t cmd;
        memcpy(&cmd, data + pos, 4);
        pos += 4;

        uint8_t opcode = (cmd >> 24) & 0x7F;
        uint16_t imm = cmd & 0xFFFF;
        uint8_t num = (cmd >> 16) & 0xFF;
        const bool irq = (cmd & 0x80000000u) != 0u;

        // Track most-recent command for VIFn_CODE emulation.
        vif1_regs.code = cmd;
        vif1_regs.num = num;

        bool stopLoop = false;
        do
        {
        if (opcode == VIF_NOP)
        {
            break;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif1_regs.cycle = imm;
            break;
        }
        else if (opcode == VIF_OFFSET)
        {
            // VIF double-buffer setup. OFFSET clears DBF and resets TOPS to BASE.
            // Do not rewrite BASE from the previous TOPS value.
            vif1_regs.ofst = imm & 0x3FFu;
            vif1_regs.tops = vif1_regs.base & 0x3FFu;
            vif1_regs.stat &= ~(1u << 7); // clear DBF
            break;
        }
        else if (opcode == VIF_BASE)
        {
            // BASE only updates the base register. TOPS changes on OFFSET/MSCAL.
            vif1_regs.base = imm & 0x3FFu;
            break;
        }
        else if (opcode == VIF_ITOP)
        {
            // ITOP VIFcode writes pending ITOPS; VU XITOP observes it after MSCAL/MSCNT.
            vif1_regs.itops = imm & 0x3FFu;
            break;
        }
        else if (opcode == VIF_STMOD)
        {
            vif1_regs.mode = imm & 3u;
            break;
        }
        else if (opcode == VIF_MSKPATH3)
        {
            // VIF command docs: MSKPATH3 uses IMMEDIATE bit 15.
            const bool wasMasked = m_path3Masked;
            m_path3Masked = (imm & 0x8000u) != 0u;
            {
                static const bool mfifoProbe = std::getenv("PS2X_MFIFO_PROBE") != nullptr;
                static uint32_t mskLogs = 0u;
                if (mfifoProbe && mskLogs++ < 32u)
                    std::fprintf(stderr, "[mfifo-probe] VIF_MSKPATH3 imm=0x%04x masked=%u\n",
                                 imm, m_path3Masked ? 1u : 0u);
            }
            if (wasMasked && !m_path3Masked)
                flushMaskedPath3Packets();
            break;
        }
        else if (opcode == VIF_MARK)
        {
            vif1_regs.mark = imm;
            vif1_regs.stat |= (1u << 6); // MRK
            break;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            static const bool mfifoProbe = std::getenv("PS2X_MFIFO_PROBE") != nullptr;
            static uint32_t flushLogs = 0u;
            if (mfifoProbe && flushLogs++ < 32u)
                std::fprintf(stderr, "[mfifo-probe] VIF_FLUSH op=0x%02x imm=0x%04x path3Masked=%u\n",
                             opcode, imm, m_path3Masked ? 1u : 0u);
            break;
        }
        else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF)
        {
            uint32_t startPC = (uint32_t)imm * 8u;

            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscalCallback)
                m_vu1MscalCallback(startPC, runTop, runItop);
            break;
        }
        else if (opcode == VIF_MSCNT)
        {
            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscntCallback)
                m_vu1MscntCallback(runTop, runItop);
            break;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4 > sizeBytes)
            {
                stopLoop = true;
                break;
            }
            uint32_t maskValue = 0;
            std::memcpy(&maskValue, data + pos, sizeof(maskValue));
            vif1_regs.mask = maskValue;
            pos += 4;
            break;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16 > sizeBytes)
            {
                stopLoop = true;
                break;
            }
            std::memcpy(vif1_regs.row, data + pos, 16);
            pos += 16;
            break;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16 > sizeBytes)
            {
                stopLoop = true;
                break;
            }
            std::memcpy(vif1_regs.col, data + pos, 16);
            pos += 16;
            break;
        }
        else if (opcode == VIF_MPG)
        {
            uint32_t destAddr = (uint32_t)imm * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            if (m_vu1Code && destAddr < PS2_VU1_CODE_SIZE && mpgBytes > 0)
            {
                uint32_t copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU1_CODE_SIZE)
                    copyBytes = PS2_VU1_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu1Code + destAddr, data + pos, copyBytes);
                    markVU1CodeModified();
                }
            }
            pos += mpgBytes;
            if (pos > sizeBytes)
            {
                stopLoop = true;
                break;
            }
            break;
        }
        else if (opcode == VIF_DIRECT || opcode == VIF_DIRECTHL)
        {
            uint32_t qwCount = (imm == 0u) ? 65536u : static_cast<uint32_t>(imm);
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            const bool directHl = (opcode == VIF_DIRECTHL);
            if (qwCount <= availableQw)
            {
                if (qwCount > 0u)
                {
                    g_diagGifPath = 2u;
                    submitGifPacket(GifPathId::Path2, data + pos, qwCount * 16u, true, directHl);
                }
                pos += qwCount * 16u;
                break;
            }

            {
                static const bool traceDialog = std::getenv("PS2X_TRACE_DIALOG_PRIMS") != nullptr;
                static uint32_t splitLogs = 0u;
                if (traceDialog && splitLogs++ < 16u)
                    std::fprintf(stderr, "[vif1:direct-split] imm=%u avail=%u\n", qwCount, availableQw);
            }

            s_vif1DirectBuffer.clear();
            s_vif1DirectBuffer.reserve(static_cast<size_t>(qwCount) * 16u);
            if (availableQw > 0u)
            {
                s_vif1DirectBuffer.insert(s_vif1DirectBuffer.end(),
                                          data + pos,
                                          data + pos + static_cast<size_t>(availableQw) * 16u);
            }
            m_vif1PendingPath2ImageQwc = qwCount - availableQw;
            m_vif1PendingPath2DirectHl = directHl;
            pos = sizeBytes;
            stopLoop = true;
            break;
        }
        else if ((opcode & 0x60) == 0x60)
        {
            uint8_t vn = (opcode >> 2) & 0x3;
            uint8_t vl = opcode & 0x3;
            const bool maskEnable = (opcode & 0x10u) != 0u;
            int components = vn + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3) ? 4 : 16;
                break;
            default:
                break;
            }
            int bitsPerVector = (vl == 3 && vn == 3) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = (bitsPerVector + 7) / 8;
            // UNPACK semantics: NUM is 8-bit and NUM==0 means 256 vectors (writes).
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);

            // STCYCL controls write cycles for UNPACK.
            uint32_t cl = vif1_regs.cycle & 0xFFu;
            uint32_t wl = (vif1_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;

            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }

            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3) & ~3u;

            uint32_t vuAddr = (uint32_t)imm & 0x3FFu;
            if ((imm & 0x8000u) != 0u)
                vuAddr = (vuAddr + (vif1_regs.tops & 0x3FFu)) & 0x3FFu;

            const bool zeroExtend = (imm & 0x4000u) != 0u;

            if (totalBytes > 0u && pos + totalBytes > sizeBytes)
            {
                static const bool traceBadTri = std::getenv("PS2X_TRACE_BAD_TRI") != nullptr;
                static uint32_t splitUnpackLogs = 0u;
                if (traceBadTri && splitUnpackLogs < 20u)
                {
                    ++splitUnpackLogs;
                    std::fprintf(stderr,
                                 "[vif1-split-unpack] op=0x%02x imm=0x%04x num=%u pos=%u totalBytes=%u sizeBytes=%u\n",
                                 opcode, imm, num, pos, totalBytes, sizeBytes);
                }
            }

            if (m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes)
            {
                const uint8_t *srcBase = data + pos;
                uint32_t srcIndex = 0u;
                bool hit340 = false;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);

                    uint32_t destVec = 0;
                    if (cl >= wl)
                    {
                        destVec = (vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu;
                    }
                    else
                    {
                        destVec = (vuAddr + writeIndex) & 0x3FFu;
                    }
                    if (destVec == 340u)
                        hit340 = true;

                    uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU1_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }

                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu1Data + destOff, sizeof(lanes));
                    uint32_t decompressed[4] = {0u, 0u, 0u, 0u};
                    bool decoded = false;

                    const uint8_t *srcVec = nullptr;
                    if (sourceAvailable && srcIndex < sourceVectorCount)
                    {
                        srcVec = srcBase + srcIndex * bytesPerVector;
                        ++srcIndex;
                        decoded = true;
                    }

                    auto extend16 = [&](uint16_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(raw)));
                    };

                    auto extend8 = [&](uint8_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
                    };

                    bool handledFormat = true;
                    if (!decoded)
                    {
                        handledFormat = false;
                    }
                    else if (vl == 0u)
                    {
                        if (components == 1)
                        {
                            uint32_t scalar = 0;
                            std::memcpy(&scalar, srcVec, sizeof(scalar));
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint32_t scalar = 0;
                                std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                                decompressed[c] = scalar;
                            }
                        }
                    }
                    else if (vl == 1u)
                    {
                        if (components == 1)
                        {
                            uint16_t raw = 0;
                            std::memcpy(&raw, srcVec, sizeof(raw));
                            const uint32_t scalar = extend16(raw);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint16_t raw = 0;
                                std::memcpy(&raw, srcVec + c * 2u, sizeof(raw));
                                decompressed[c] = extend16(raw);
                            }
                        }
                    }
                    else if (vl == 2u)
                    {
                        if (components == 1)
                        {
                            const uint32_t scalar = extend8(srcVec[0]);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                decompressed[c] = extend8(srcVec[c]);
                            }
                        }
                    }
                    else if (vl == 3u && vn == 3u)
                    {
                        // V4-5: packed color-like format in a single 16-bit value.
                        uint16_t packed = 0;
                        std::memcpy(&packed, srcVec, sizeof(packed));
                        decompressed[0] = (packed & 0x1Fu) << 3;
                        decompressed[1] = ((packed >> 5) & 0x1Fu) << 3;
                        decompressed[2] = ((packed >> 10) & 0x1Fu) << 3;
                        decompressed[3] = ((packed >> 15) & 0x01u) << 7;
                    }
                    else
                    {
                        handledFormat = false;
                    }

                    // Unknown compressed format fallback: preserve legacy raw-copy behavior.
                    if (!handledFormat && decoded && !maskEnable && (vif1_regs.mode == 0u || vif1_regs.mode == 3u))
                    {
                        uint32_t copyBytes = (bytesPerVector < 16u) ? bytesPerVector : 16u;
                        std::memcpy(m_vu1Data + destOff, srcVec, copyBytes);
                        continue;
                    }

                    const bool canAdd = (vl != 3u || vn != 3u);
                    const uint32_t mode = vif1_regs.mode & 3u;
                    const uint32_t colIdx = (cyclePos > 3u) ? 3u : cyclePos;
                    const uint32_t maskCycle = (cyclePos > 3u) ? 3u : cyclePos;

                    for (uint32_t field = 0u; field < 4u; ++field)
                    {
                        uint32_t maskSpec = 0u;
                        if (maskEnable)
                        {
                            const uint32_t shift = ((maskCycle * 4u) + field) * 2u;
                            maskSpec = (vif1_regs.mask >> shift) & 0x3u;
                        }

                        // In fill-write cycles with suspended source reads, treat raw-data selections as row-fill.
                        if (!decoded && maskSpec == 0u)
                            maskSpec = 1u;

                        uint32_t writeVal = lanes[field];
                        if (maskSpec == 0u)
                        {
                            if (handledFormat)
                            {
                                writeVal = decompressed[field];
                                if (canAdd && (mode == 1u || mode == 2u))
                                {
                                    writeVal = writeVal + vif1_regs.row[field];
                                    if (mode == 2u)
                                        vif1_regs.row[field] = writeVal;
                                }
                            }
                        }
                        else if (maskSpec == 1u)
                        {
                            writeVal = vif1_regs.row[field];
                        }
                        else if (maskSpec == 2u)
                        {
                            writeVal = vif1_regs.col[colIdx];
                        }
                        else
                        {
                            continue; // write-protect
                        }

                        lanes[field] = writeVal;
                    }

                    std::memcpy(m_vu1Data + destOff, lanes, sizeof(lanes));
                }
                if (hit340)
                {
                    static const bool traceBadTri = std::getenv("PS2X_TRACE_BAD_TRI") != nullptr;
                    static uint32_t unpack340Logs = 0u;
                    if (traceBadTri && unpack340Logs < 15u)
                    {
                        ++unpack340Logs;
                        const long long rdramOff = (m_rdram && data >= m_rdram && data < m_rdram + PS2_RAM_SIZE)
                                                       ? static_cast<long long>(data - m_rdram)
                                                       : -1ll;
                        std::fprintf(stderr,
                                     "[vif1-hit-340] rdramOff=0x%llx vuAddr=%u tops=%u op=0x%02x imm=0x%04x num=%u cl=%u wl=%u mode=%u words:",
                                     rdramOff, vuAddr, vif1_regs.tops, opcode, imm, num, cl, wl, vif1_regs.mode);
                        for (uint32_t i = 0u; i < 10u; ++i)
                        {
                            uint32_t w = 0u;
                            const uint32_t off = ((340u + i) & 0x3FFu) * 16u;
                            if (off + 4u <= PS2_VU1_DATA_SIZE)
                                std::memcpy(&w, m_vu1Data + off, sizeof(w));
                            std::fprintf(stderr, " %u", w);
                        }
                        std::fprintf(stderr, "\n");
                    }
                }
            }
            pos += totalBytes;

            if (pos > sizeBytes)
            {
                stopLoop = true;
                break;
            }
            break;
        }
        else
        {
            break;
        }
        } while (false);

        if (stopLoop)
            break;

        if (irq)
        {
            vif1_regs.stat |= (1u << 11); // INT
            return pos;
        }
    }
    return std::nullopt;
}
