#include "MiniTest.h"
#include "runtime/ps2_pad_autocross.h"

#include <cstdint>

void register_ps2_pad_autocross_tests()
{
    MiniTest::Case("PS2PadAutocross", [](TestCase &tc)
    {
        tc.Run("plain mode holds Cross for the press window and then lets go", [](TestCase &t)
        {
            t.Equals(static_cast<uint32_t>(padautocross::buttonsAt(0u, "1").value_or(0u)), 0xBFFFu, "Cross down");
            t.Equals(static_cast<uint32_t>(padautocross::buttonsAt(11u, "1").value_or(0u)), 0xBFFFu, "still down");
            t.IsFalse(padautocross::buttonsAt(12u, "1").has_value(), "pad left alone");
            t.IsFalse(padautocross::buttonsAt(89u, "1").has_value(), "until the period ends");
            t.Equals(static_cast<uint32_t>(padautocross::buttonsAt(90u, "1").value_or(0u)), 0xBFFFu, "next period");
        });

        tc.Run("continue mode: Left, release, Cross, release, three ticks each", [](TestCase &t)
        {
            const uint32_t expected[4] = {0xFF7Fu, 0xFFFFu, 0xBFFFu, 0xFFFFu};
            for (uint32_t tick = 0u; tick < padautocross::kPressTicks; ++tick)
                t.Equals(static_cast<uint32_t>(padautocross::buttonsAt(tick, "continue").value_or(0u)),
                         expected[tick / 3u], "phase by tick");
            t.IsFalse(padautocross::buttonsAt(12u, "continue").has_value(), "pad left alone after the window");
        });

        tc.Run("a game reading every other tick sees both presses and a release between", [](TestCase &t)
        {
            for (uint32_t offset = 0u; offset < 2u; ++offset)
            {
                bool left = false, releasedAfterLeft = false, cross = false;
                for (uint32_t tick = offset; tick < padautocross::kPressTicks; tick += 2u)
                {
                    const uint16_t buttons = padautocross::buttonsAt(tick, "continue").value_or(0xFFFFu);
                    left = left || buttons == 0xFF7Fu;
                    releasedAfterLeft = releasedAfterLeft || (left && buttons == 0xFFFFu);
                    cross = cross || (releasedAfterLeft && buttons == 0xBFFFu);
                }
                t.IsTrue(left && releasedAfterLeft && cross, "Left, release, Cross in order");
            }
        });
    });
}
