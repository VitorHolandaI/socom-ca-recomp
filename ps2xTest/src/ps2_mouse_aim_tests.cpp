#include "MiniTest.h"
#include "runtime/ps2_mouse_aim.h"

#include <cmath>
#include <stdexcept>
#include <string>

namespace
{
    constexpr float kFullRate = 1200.0f;

    // Counts the game would turn by, sampling the stick every `periodSec`.
    float deflectedCounts(ps2_mouseaim::MouseAimBudget &budget, double startSec, double periodSec, int samples)
    {
        float total = 0.0f;
        for (int i = 1; i <= samples; ++i)
            total += budget.advance(startSec + periodSec * i).x * kFullRate * static_cast<float>(periodSec);
        return total;
    }
}

void register_ps2_mouse_aim_tests()
{
    MiniTest::Case("PS2MouseAim", [](TestCase &tc)
    {
        tc.Run("two reads at the same instant see the same stick", [](TestCase &t)
        {
            ps2_mouseaim::MouseAimBudget budget(kFullRate);
            budget.advance(1.0);
            budget.add(12.0f, -6.0f);
            const ps2_mouseaim::Stick first = budget.advance(1.016);
            const ps2_mouseaim::Stick second = budget.advance(1.016);
            t.IsTrue(first.x > 0.0f && first.y < 0.0f, "motion reaches the first reader");
            t.IsTrue(first.x == second.x && first.y == second.y, "second reader is not starved");
        });

        tc.Run("steady motion holds the stick at speed over full rate", [](TestCase &t)
        {
            ps2_mouseaim::MouseAimBudget budget(kFullRate);
            ps2_mouseaim::Stick stick{};
            for (int tick = 0; tick < 120; ++tick)
            {
                budget.add(10.0f, 0.0f); // 600 counts/s at 60 Hz
                stick = budget.advance(2.0 + tick / 60.0);
            }
            t.IsTrue(std::fabs(stick.x - 0.5f) < 0.05f, "600 of 1200 counts/s is half deflection");
            t.IsTrue(stick.y == 0.0f, "no vertical drift");
        });

        tc.Run("an impulse is paid out in full at 60 Hz and at 30 Hz", [](TestCase &t)
        {
            for (const double period : {1.0 / 60.0, 1.0 / 30.0})
            {
                ps2_mouseaim::MouseAimBudget budget(kFullRate);
                budget.advance(5.0);
                budget.add(30.0f, 0.0f);
                const float paid = deflectedCounts(budget, 5.0, period, 60);
                t.IsTrue(std::fabs(paid - 30.0f) < 3.0f,
                         "paid " + std::to_string(paid) + " of 30 counts at period " + std::to_string(period));
            }
        });

        tc.Run("a fast flick saturates, keeps its direction and stops coasting", [](TestCase &t)
        {
            ps2_mouseaim::MouseAimBudget budget(kFullRate);
            budget.advance(0.0);
            budget.add(3000.0f, 1000.0f);
            const ps2_mouseaim::Stick stick = budget.advance(0.01);
            t.IsTrue(std::fabs(std::hypot(stick.x, stick.y) - 1.0f) < 1e-3f, "magnitude clamps to 1");
            t.IsTrue(std::fabs(stick.x / stick.y - 3.0f) < 0.01f, "direction is preserved");
            const double afterCoast = 0.01 + ps2_mouseaim::kMaxCoastSec + 0.3;
            ps2_mouseaim::Stick last{};
            for (double now = 0.02; now < afterCoast; now += 1.0 / 60.0)
                last = budget.advance(now);
            t.IsTrue(last.x == 0.0f && last.y == 0.0f, "the excess is dropped, not paid for seconds");
        });

        tc.Run("the stick returns to exact rest after the mouse stops", [](TestCase &t)
        {
            ps2_mouseaim::MouseAimBudget budget(kFullRate);
            budget.advance(0.0);
            budget.add(2.0f, 1.0f);
            ps2_mouseaim::Stick last{1.0f, 1.0f};
            for (int tick = 1; tick <= 12; ++tick)
                last = budget.advance(tick / 60.0);
            t.IsTrue(last.x == 0.0f && last.y == 0.0f, "no residual creep 200 ms later");
        });

        tc.Run("reset drops pending motion", [](TestCase &t)
        {
            ps2_mouseaim::MouseAimBudget budget(kFullRate);
            budget.advance(0.0);
            budget.add(50.0f, 50.0f);
            budget.reset();
            const ps2_mouseaim::Stick stick = budget.advance(0.016);
            t.IsTrue(stick.x == 0.0f && stick.y == 0.0f, "nothing left after reset");
        });

        tc.Run("a non-positive full rate is rejected with the value", [](TestCase &t)
        {
            bool threw = false;
            try
            {
                ps2_mouseaim::MouseAimBudget budget(0.0f);
            }
            catch (const std::invalid_argument &error)
            {
                threw = std::string(error.what()).find("0.0") != std::string::npos;
            }
            t.IsTrue(threw, "invalid_argument names the offending rate");
        });
    });
}
