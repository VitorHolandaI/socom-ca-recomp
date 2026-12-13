#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// PS2X_VU1_TRACE_INTERPRETED: which pairs of the VU1 microprogram still run
// in the interpreter although the compiled blocks are on. Example line:
// [vu1-interp] interpreted=3 compiled=1000 top: 0x0520=2 0x1698=1
namespace vu1trace
{
    struct PcCount
    {
        uint32_t pc;
        uint64_t pairs;
    };

    class InterpretedPcHistogram
    {
    public:
        void note(uint32_t pc)
        {
            ++m_pairs[(pc >> 3) & (kPairSlots - 1u)];
            ++m_total;
        }

        uint64_t total() const { return m_total; }

        // The `limit` PCs with most interpreted pairs, busiest first.
        std::vector<PcCount> top(size_t limit) const
        {
            std::vector<PcCount> seen;
            for (uint32_t slot = 0u; slot < kPairSlots; ++slot)
                if (m_pairs[slot] != 0u)
                    seen.push_back({slot << 3, m_pairs[slot]});
            std::sort(seen.begin(), seen.end(),
                      [](const PcCount &a, const PcCount &b) { return a.pairs > b.pairs; });
            if (seen.size() > limit)
                seen.resize(limit);
            return seen;
        }

        void clear()
        {
            m_pairs.fill(0u);
            m_total = 0u;
        }

    private:
        static constexpr uint32_t kPairSlots = 2048u; // 16 KB of code, 8 bytes a pair
        std::array<uint64_t, kPairSlots> m_pairs{};
        uint64_t m_total = 0u;
    };

    inline std::string reportLine(const InterpretedPcHistogram &histogram, uint64_t compiledPairs, size_t limit)
    {
        std::string line = "[vu1-interp] interpreted=" + std::to_string(histogram.total()) +
                           " compiled=" + std::to_string(compiledPairs) + " top:";
        for (const PcCount &entry : histogram.top(limit))
        {
            char text[40]{};
            std::snprintf(text, sizeof(text), " 0x%04X=%llu", entry.pc,
                          static_cast<unsigned long long>(entry.pairs));
            line += text;
        }
        return line;
    }

    // Called for each pair the VU1 interprets while its compiled blocks are
    // on; prints a report line every million of them when the key is set.
    void traceInterpretedPair(uint32_t pc, uint64_t compiledPairs);
}
