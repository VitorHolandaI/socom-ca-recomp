#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

// PS2X_VU0_TRACE_CALLERS: which game code starts VU0 microprograms the most,
// keyed by entry and by the EE return address. Example line:
// [vu0-callers] calls=3 top: 0x020<-0x0039A6F0=2 0x010<-0x002FE7C4=1
namespace vu0trace
{
    struct CallerCount
    {
        uint32_t entry;
        uint32_t returnAddress;
        uint64_t calls;
    };

    class CallerHistogram
    {
    public:
        void note(uint32_t entry, uint32_t returnAddress)
        {
            ++m_calls[(static_cast<uint64_t>(entry) << 32) | returnAddress];
            ++m_total;
        }

        uint64_t total() const { return m_total; }

        // The `limit` (entry, caller) rows with most calls, busiest first.
        std::vector<CallerCount> top(size_t limit) const
        {
            std::vector<CallerCount> rows;
            rows.reserve(m_calls.size());
            for (const auto &[key, calls] : m_calls)
                rows.push_back({static_cast<uint32_t>(key >> 32), static_cast<uint32_t>(key), calls});
            // Ties broken by key so the report does not depend on hash order.
            std::sort(rows.begin(), rows.end(), [](const CallerCount &a, const CallerCount &b)
            {
                if (a.calls != b.calls)
                    return a.calls > b.calls;
                return a.entry != b.entry ? a.entry < b.entry : a.returnAddress < b.returnAddress;
            });
            if (rows.size() > limit)
                rows.resize(limit);
            return rows;
        }

        void clear()
        {
            m_calls.clear();
            m_total = 0u;
        }

    private:
        std::unordered_map<uint64_t, uint64_t> m_calls;
        uint64_t m_total = 0u;
    };

    inline std::string reportLine(const CallerHistogram &histogram, size_t limit)
    {
        std::string line = "[vu0-callers] calls=" + std::to_string(histogram.total()) + " top:";
        for (const CallerCount &row : histogram.top(limit))
        {
            char text[48]{};
            std::snprintf(text, sizeof(text), " 0x%03X<-0x%08X=%llu", row.entry, row.returnAddress,
                          static_cast<unsigned long long>(row.calls));
            line += text;
        }
        return line;
    }

    // Called at each VU0 microprogram start; prints a report line every
    // 200,000 calls when the key is set.
    void traceMicroprogramCall(uint32_t entry, uint32_t returnAddress);
}
