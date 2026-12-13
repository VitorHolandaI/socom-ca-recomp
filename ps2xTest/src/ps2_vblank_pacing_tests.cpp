#include "MiniTest.h"
#include "runtime/ps2_vblank_pacing.h"

#include <chrono>

namespace
{
    using Clock = std::chrono::steady_clock;
    constexpr std::chrono::microseconds kPeriod{16667};
}

void register_ps2_vblank_pacing_tests()
{
    MiniTest::Case("PS2VBlankPacing", [](TestCase &tc)
    {
        tc.Run("on-time and slightly late vblanks keep the fixed schedule", [](TestCase &t)
        {
            const Clock::time_point due = Clock::time_point{} + std::chrono::seconds(10);
            t.IsTrue(ps2_vblank::nextHostDeadline(due, due, kPeriod) == due + kPeriod, "on time");
            const auto late = due + std::chrono::milliseconds(20);
            t.IsTrue(ps2_vblank::nextHostDeadline(due, late, kPeriod) == due + kPeriod,
                     "20 ms of jitter is repaid");
        });

        tc.Run("a long stall is forgiven instead of replayed fast", [](TestCase &t)
        {
            const Clock::time_point due = Clock::time_point{} + std::chrono::seconds(10);
            Clock::time_point now = due + std::chrono::seconds(5);
            Clock::time_point next = ps2_vblank::nextHostDeadline(due, now, kPeriod);
            int overdue = 0;
            while (next <= now && overdue < 1000)
            {
                ++overdue;
                next = ps2_vblank::nextHostDeadline(next, now, kPeriod);
            }
            t.IsTrue(overdue <= ps2_vblank::kMaxBacklogPeriods + 1, "only a short burst after a stall");
        });
    });
}
