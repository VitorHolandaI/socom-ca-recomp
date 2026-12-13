#include "MiniTest.h"
#include "runtime/ps2_vu0_caller_trace.h"

#include <string>

void register_ps2_vu0_caller_trace_tests()
{
    MiniTest::Case("PS2VU0CallerTrace", [](TestCase &tc)
    {
        tc.Run("top lists the busiest entry and caller first", [](TestCase &t)
        {
            vu0trace::CallerHistogram histogram;
            for (uint32_t i = 0u; i < 3u; ++i)
                histogram.note(0x10u, 0x2FE7C4u);
            for (uint32_t i = 0u; i < 7u; ++i)
                histogram.note(0x20u, 0x39A6F0u);
            histogram.note(0x10u, 0x39A6F0u);
            t.Equals(histogram.total(), static_cast<uint64_t>(11u), "every call counted");

            const std::vector<vu0trace::CallerCount> top = histogram.top(2u);
            t.Equals(top.size(), static_cast<size_t>(2u), "limit respected");
            t.Equals(top[0].entry, 0x20u, "busiest entry");
            t.Equals(top[0].returnAddress, 0x39A6F0u, "its caller");
            t.Equals(top[0].calls, static_cast<uint64_t>(7u), "its count");
            t.Equals(top[1].entry, 0x10u, "same caller, other entry, is its own row");
            t.Equals(top[1].returnAddress, 0x2FE7C4u, "second caller");
        });

        tc.Run("clear empties it", [](TestCase &t)
        {
            vu0trace::CallerHistogram histogram;
            histogram.note(0x70u, 0x100000u);
            histogram.clear();
            t.Equals(histogram.total(), static_cast<uint64_t>(0u), "total cleared");
            t.IsTrue(histogram.top(4u).empty(), "rows cleared");
        });

        tc.Run("the report line names total, entry and return address", [](TestCase &t)
        {
            vu0trace::CallerHistogram histogram;
            histogram.note(0x20u, 0x39A6F0u);
            histogram.note(0x20u, 0x39A6F0u);
            histogram.note(0x10u, 0x2FE7C4u);
            t.Equals(vu0trace::reportLine(histogram, 4u),
                     std::string("[vu0-callers] calls=3 top: 0x020<-0x0039A6F0=2 0x010<-0x002FE7C4=1"), "line");
        });
    });
}
