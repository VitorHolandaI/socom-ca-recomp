#include "MiniTest.h"
#include "runtime/ps2_vu1_command_trace.h"

#include <string>

namespace
{
    uint32_t entryOf(uint32_t command)
    {
        return vu1cmd::kTableStart + command * 8u;
    }

    bool has(const std::string &report, const char *text)
    {
        return report.find(text) != std::string::npos;
    }
}

void register_ps2_vu1_command_trace_tests()
{
    MiniTest::Case("PS2Vu1CommandTrace", [](TestCase &tc)
    {
        tc.Run("time goes to the running command and the program to its kind", [](TestCase &t)
        {
            vu1cmd::CommandProfile profile;
            profile.seePc(0x1748u, 100u);
            profile.seePc(entryOf(80u), 110u); // skinning
            profile.seePc(entryOf(10u), 140u);
            profile.endProgram(200u);
            const std::string report = profile.report();
            t.IsTrue(has(report, "skinned=100.0%/1"), report.c_str());
            t.IsTrue(has(report, "op80=30.0%/1") && has(report, "op10=60.0%/1"), report.c_str());
        });

        tc.Run("the idle gap between programs is not counted", [](TestCase &t)
        {
            vu1cmd::CommandProfile profile;
            profile.seePc(entryOf(10u), 0u);
            profile.endProgram(50u);
            profile.seePc(entryOf(2u), 1000u); // clipper
            profile.endProgram(1050u);
            const std::string report = profile.report();
            t.IsTrue(has(report, "static=50.0%/1") && has(report, "clipped=50.0%/1"), report.c_str());
        });

        tc.Run("batches are grouped by their command list, costliest first", [](TestCase &t)
        {
            vu1cmd::CommandProfile profile;
            uint64_t now = 0u;
            const auto batch = [&](uint32_t first, uint32_t second, uint64_t length)
            {
                profile.seePc(entryOf(first), now);
                profile.seePc(entryOf(second), now + 1u);
                now += length;
                profile.endProgram(now);
            };
            batch(94u, 10u, 10u);
            batch(94u, 38u, 60u);
            batch(94u, 10u, 30u);
            const std::string lists = profile.reportLists(8u);
            t.IsTrue(has(lists, "[94 38]=60.0%/1; [94 10]=40.0%/2"), lists.c_str());
            t.IsTrue(!has(profile.reportLists(1u), "[94 10]"), "only the asked amount");
        });

        tc.Run("geometry drawn after the last bone batch counts as skinned", [](TestCase &t)
        {
            vu1cmd::CommandProfile profile;
            profile.seePc(vu1cmd::kSkinTail, 0u);
            profile.seePc(entryOf(92u), 1u);
            profile.endProgram(10u);
            t.IsTrue(has(profile.report(), "skinned=100.0%/1"), profile.report().c_str());
            const std::string lists = profile.reportLists(4u);
            t.IsTrue(has(lists, "[pele 92]=100.0%/1"), lists.c_str());
        });

        tc.Run("seeing the same entry twice in a row counts one command", [](TestCase &t)
        {
            vu1cmd::CommandProfile profile;
            profile.seePc(entryOf(18u), 0u);
            profile.seePc(entryOf(18u), 4u);
            profile.endProgram(10u);
            t.IsTrue(has(profile.report(), "op18=100.0%/1"), profile.report().c_str());
        });
    });
}
