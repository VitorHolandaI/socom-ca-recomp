#pragma once

#include "runtime/ps2_vif1_stall_scan.h"

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

namespace vif1test
{
    using VifWords = std::vector<uint32_t>;

    inline void appendRandomCommand(VifWords &words, std::mt19937 &random, uint32_t &cycle)
    {
        const uint32_t irq = random() % 12u == 0u ? 0x80000000u : 0u;
        const auto emit = [&](uint32_t opcode, uint32_t num, uint32_t imm, size_t payload)
        {
            words.push_back(irq | (opcode << 24) | (num << 16) | imm);
            for (size_t index = 0u; index < payload; ++index)
                words.push_back(0u);
        };
        switch (random() % 9u)
        {
        case 0:
            cycle = (random() % 5u) | ((random() % 5u) << 8);
            return emit(VIF_STCYCL, 0u, cycle, 0u);
        case 1:
            return emit(VIF_STMASK, 0u, 0u, 1u);
        case 2:
            return emit(random() % 2u ? VIF_STROW : VIF_STCOL, 0u, 0u, 4u);
        case 3:
        {
            const uint32_t count = 1u + random() % 4u;
            return emit(VIF_MPG, count, random() % 64u, count * 2u);
        }
        case 4:
        {
            const uint32_t qwords = 1u + random() % 3u;
            return emit(random() % 2u ? VIF_DIRECT : VIF_DIRECTHL, 0u, qwords, qwords * 4u);
        }
        case 5:
        case 6:
        case 7:
        {
            const uint32_t vn = random() % 4u;
            const uint32_t vl = random() % 4u;
            const uint32_t num = 1u + random() % 9u;
            const uint32_t bits = vl == 3u ? (vn == 3u ? 16u : (vn + 1u) * 16u) : (vn + 1u) * (32u >> vl);
            const uint32_t cl = std::max(cycle & 0xFFu, 1u);
            const uint32_t wl = std::max((cycle >> 8) & 0xFFu, 1u);
            const uint32_t sources = cl < wl ? num / wl * cl + std::min(num % wl, cl) : num;
            const uint32_t bytes = (sources * ((bits + 7u) / 8u) + 3u) & ~3u;
            return emit(0x60u | (vn << 2) | vl, num, random() % 128u, bytes / 4u);
        }
        default:
        {
            const uint32_t plain[] = {VIF_NOP, VIF_OFFSET, VIF_BASE, VIF_ITOP,
                                      VIF_STMOD, VIF_MARK, VIF_FLUSH, VIF_MSCNT};
            return emit(plain[random() % 8u], 0u, random() % 64u, 0u);
        }
        }
    }
}
