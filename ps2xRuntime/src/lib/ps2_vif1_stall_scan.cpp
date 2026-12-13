#include "runtime/ps2_vif1_stall_scan.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
    // Source bytes of an UNPACK; the formats mirror processVIF1Data.
    uint64_t unpackBytes(uint32_t opcode, uint32_t num, uint32_t cycle)
    {
        const uint32_t vn = (opcode >> 2) & 3u;
        const uint32_t vl = opcode & 3u;
        const uint32_t componentBits = vl == 0u ? 32u : vl == 2u ? 8u : 16u;
        const uint32_t vectorBits = vl == 3u && vn == 3u ? 16u : (vn + 1u) * componentBits;
        const uint32_t writes = num == 0u ? 256u : num;
        const uint32_t cl = std::max(cycle & 0xFFu, 1u);
        const uint32_t wl = std::max((cycle >> 8) & 0xFFu, 1u);
        const uint32_t sources = cl < wl ? writes / wl * cl + std::min(writes % wl, cl) : writes;
        return (static_cast<uint64_t>(sources) * ((vectorBits + 7u) / 8u) + 3u) & ~3ull;
    }

    // Bytes that follow the VIFcode, DIRECT excluded.
    uint64_t payloadBytes(uint32_t opcode, uint32_t num, uint32_t cycle)
    {
        if (opcode == VIF_STMASK)
            return 4u;
        if (opcode == VIF_STROW || opcode == VIF_STCOL)
            return 16u;
        if (opcode == VIF_MPG)
            return (num == 0u ? 256u : num) * 8u;
        if ((opcode & 0x60u) == 0x60u)
            return unpackBytes(opcode, num, cycle);
        return 0u;
    }
}

std::optional<uint32_t> scanVif1Block(Vif1ScanState &state, const uint8_t *data,
                                      uint32_t sizeBytes)
{
    uint64_t pos = 0u;
    while (pos + 4u <= sizeBytes)
    {
        if (state.pendingImageQwc != 0u)
        {
            const uint64_t available = (sizeBytes - pos) / 16u;
            if (available == 0u)
                break;
            const uint32_t chunk = static_cast<uint32_t>(
                std::min<uint64_t>(state.pendingImageQwc, available));
            pos += chunk * 16ull;
            state.pendingImageQwc -= chunk;
            continue;
        }

        uint32_t cmd = 0u;
        std::memcpy(&cmd, data + pos, sizeof(cmd));
        pos += 4u;
        const uint32_t opcode = (cmd >> 24) & 0x7Fu;
        const uint32_t imm = cmd & 0xFFFFu;
        if (opcode == VIF_STCYCL)
            state.cycle = imm;
        if (opcode == VIF_DIRECT || opcode == VIF_DIRECTHL)
        {
            const uint32_t quadwords = imm == 0u ? 65536u : imm;
            const uint32_t available = static_cast<uint32_t>((sizeBytes - pos) / 16u);
            if (quadwords > available)
            {
                state.pendingImageQwc = quadwords - available;
                break; // a split DIRECT never raises the interrupt
            }
            pos += quadwords * 16ull;
        }
        else
        {
            pos += payloadBytes(opcode, (cmd >> 16) & 0xFFu, state.cycle);
            if (pos > sizeBytes)
                break;
        }
        if ((cmd & 0x80000000u) != 0u)
            return static_cast<uint32_t>(pos);
    }
    return std::nullopt;
}

bool vif1ScanCheckEnabled()
{
    static const bool enabled = std::getenv("PS2X_VIF1_SCAN_CHECK") != nullptr;
    return enabled;
}

void reportVif1Scan(std::optional<uint32_t> predicted, std::optional<uint32_t> actual)
{
    static uint64_t blocks = 0u;
    static uint64_t stalls = 0u;
    static uint64_t mismatches = 0u;
    ++blocks;
    stalls += actual ? 1u : 0u;
    if (predicted != actual && mismatches++ < 16u)
        std::fprintf(stderr, "{\"event\":\"vif1_scan_mismatch\",\"block\":%llu,\"predicted\":%lld,\"actual\":%lld}\n",
                     static_cast<unsigned long long>(blocks),
                     predicted ? static_cast<long long>(*predicted) : -1ll,
                     actual ? static_cast<long long>(*actual) : -1ll);
    if (blocks % 100000u == 0u)
        std::fprintf(stderr, "{\"event\":\"vif1_scan\",\"blocks\":%llu,\"stalls\":%llu,\"mismatches\":%llu}\n",
                     static_cast<unsigned long long>(blocks),
                     static_cast<unsigned long long>(stalls),
                     static_cast<unsigned long long>(mismatches));
}
