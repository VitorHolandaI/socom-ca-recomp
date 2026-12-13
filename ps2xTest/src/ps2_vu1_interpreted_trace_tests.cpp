#include "MiniTest.h"
#include "runtime/ps2_vu1_interpreted_trace.h"

#include <string>

void register_ps2_vu1_interpreted_trace_tests()
{
    MiniTest::Case("PS2VU1InterpretedTrace", [](TestCase &tc)
    {
        tc.Run("top lists the busiest PCs first", [](TestCase &t)
        {
            vu1trace::InterpretedPcHistogram histogram;
            for (uint32_t i = 0u; i < 5u; ++i)
                histogram.note(0x1758u);
            for (uint32_t i = 0u; i < 9u; ++i)
                histogram.note(0x0988u);
            histogram.note(0x3FF8u);
            t.Equals(histogram.total(), static_cast<uint64_t>(15u), "every pair counted");

            const std::vector<vu1trace::PcCount> top = histogram.top(2u);
            t.Equals(top.size(), static_cast<size_t>(2u), "limit respected");
            t.Equals(top[0].pc, 0x0988u, "busiest first");
            t.Equals(top[0].pairs, static_cast<uint64_t>(9u), "its count");
            t.Equals(top[1].pc, 0x1758u, "then the next");
            t.Equals(histogram.top(10u).size(), static_cast<size_t>(3u), "PCs never seen are left out");
        });

        tc.Run("the PC wraps at the 16 KB of VU1 code and clear empties it", [](TestCase &t)
        {
            vu1trace::InterpretedPcHistogram histogram;
            histogram.note(0x4008u);
            t.Equals(histogram.top(1u)[0].pc, 0x0008u, "wrapped PC");
            histogram.clear();
            t.Equals(histogram.total(), static_cast<uint64_t>(0u), "total cleared");
            t.IsTrue(histogram.top(4u).empty(), "counts cleared");
        });

        tc.Run("the report line names total and PCs", [](TestCase &t)
        {
            vu1trace::InterpretedPcHistogram histogram;
            histogram.note(0x0520u);
            histogram.note(0x0520u);
            histogram.note(0x1698u);
            t.Equals(vu1trace::reportLine(histogram, 1000u, 4u),
                     std::string("[vu1-interp] interpreted=3 compiled=1000 top: 0x0520=2 0x1698=1"), "line");
        });
    });
}
