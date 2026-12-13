#include "MiniTest.h"
#include "runtime/ps2_pc_controls.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

void register_ps2_pc_controls_tests()
{
    MiniTest::Case("PS2PcControls", [](TestCase &tc)
    {
        tc.Run("wheel adjusts moveScale in 0.10 steps clamped to [0.25, 1.00]", [](TestCase &t)
        {
            ps2_pccontrols::PcControlsState state;
            t.IsTrue(std::fabs(state.moveScale - 1.00f) < 1e-5f, "starts at 1.00");

            ps2_pccontrols::adjustMoveScale(state, -3, 1.0);
            t.IsTrue(std::fabs(state.moveScale - 0.70f) < 1e-5f, "step down 3 notches -> 0.70");

            ps2_pccontrols::adjustMoveScale(state, -10, 2.0);
            t.IsTrue(std::fabs(state.moveScale - 0.25f) < 1e-5f, "clamped at 0.25");

            ps2_pccontrols::adjustMoveScale(state, 20, 3.0);
            t.IsTrue(std::fabs(state.moveScale - 1.00f) < 1e-5f, "clamped at 1.00");
        });

        tc.Run("scaleLeftStick normalizes diagonals and respects sprint override", [](TestCase &t)
        {
            float ax = 1.0f, ay = -1.0f;
            ps2_pccontrols::scaleLeftStick(ax, ay, 0.50f, false);
            const float mag = std::hypot(ax, ay);
            t.IsTrue(std::fabs(mag - 0.50f) < 1e-4f, "diagonal magnitude equals moveScale");

            float sx = 1.0f, sy = 0.0f;
            ps2_pccontrols::scaleLeftStick(sx, sy, 0.30f, true);
            t.IsTrue(std::fabs(sx - 1.00f) < 1e-5f, "sprint forces 1.00");
        });

        tc.Run("applyAntiDeadzone jumps past deadzone for non-zero aim and keeps zero at zero", [](TestCase &t)
        {
            float rx = 0.0f, ry = 0.05f;
            ps2_pccontrols::applyAntiDeadzone(rx, ry, 0.18f);
            t.IsTrue(rx == 0.0f, "zero stays zero");
            t.IsTrue(ry > 0.18f && ry < 0.25f, "small positive jumps just past deadzone");

            float nx = -1.0f, ny = 0.0f;
            ps2_pccontrols::applyAntiDeadzone(nx, ny, 0.18f);
            t.IsTrue(std::fabs(nx - (-1.0f)) < 1e-5f, "full deflection stays -1.0");
        });

        tc.Run("paceMeterAlpha stays full below 1.0 and settles at idle alpha after 1.5s at 1.0", [](TestCase &t)
        {
            ps2_pccontrols::PcControlsState state;
            ps2_pccontrols::adjustMoveScale(state, -2, 10.0);
            t.IsTrue(ps2_pccontrols::paceMeterAlpha(state, 50.0) == 1.0f, "always full below 1.0");

            ps2_pccontrols::adjustMoveScale(state, 2, 10.0);
            t.IsTrue(ps2_pccontrols::paceMeterAlpha(state, 10.5) == 1.0f, "full right after returning to 1.0");
            t.IsTrue(std::fabs(ps2_pccontrols::paceMeterAlpha(state, 12.0) - ps2_pccontrols::kIdlePaceAlpha) < 1e-5f,
                     "settles to idle alpha after 1.5s at 1.0");
        });

        tc.Run("shared mouse delta accumulates and clears on take", [](TestCase &t)
        {
            ps2_pccontrols::SharedPaceState shared;
            ps2_pccontrols::addMouseDelta(shared, 3.5f, -2.0f);
            ps2_pccontrols::addMouseDelta(shared, 1.5f, 5.0f);
            float dx = 0.0f, dy = 0.0f;
            ps2_pccontrols::takeMouseDelta(shared, dx, dy);
            t.IsTrue(std::fabs(dx - 5.0f) < 1e-5f && std::fabs(dy - 3.0f) < 1e-5f, "accumulated dx/dy");

            ps2_pccontrols::takeMouseDelta(shared, dx, dy);
            t.IsTrue(dx == 0.0f && dy == 0.0f, "cleared after take");
        });

        tc.Run("shared wheel notches accumulate and clear on take", [](TestCase &t)
        {
            ps2_pccontrols::SharedPaceState shared;
            ps2_pccontrols::addWheelDelta(shared, 2);
            ps2_pccontrols::addWheelDelta(shared, -3);
            t.IsTrue(ps2_pccontrols::takeWheelDelta(shared) == -1, "accumulated notches");
            t.IsTrue(ps2_pccontrols::takeWheelDelta(shared) == 0, "cleared after take");
        });

        tc.Run("AdsHoldToToggle cycles 0->1->2->0 in toggle mode and supports hold mode", [](TestCase &t)
        {
            ps2_pccontrols::AdsHoldToToggle ads;
            auto p = ads.update(false, false, 1.00, 2);
            t.IsTrue(!p.zoomIn && !p.zoomOut, "idle stays false");

            // Toggle mode (2 levels): press 1 -> level 1 (zoomIn).
            p = ads.update(true, false, 1.00, 2);
            t.IsTrue(p.zoomIn && !p.zoomOut, "1st press pulses zoomIn");
            p = ads.update(false, false, 1.10, 2);
            t.IsTrue(!p.zoomIn && !p.zoomOut, "release does nothing in toggle mode");

            // Press 2 -> level 2 (zoomIn).
            p = ads.update(true, false, 1.20, 2);
            t.IsTrue(p.zoomIn && !p.zoomOut, "2nd press pulses zoomIn");
            p = ads.update(false, false, 1.30, 2);
            t.IsTrue(!p.zoomIn && !p.zoomOut, "release at level 2 does nothing");

            // Press 3 -> back to level 0 (two zoomOut pulses separated by gap).
            p = ads.update(true, false, 1.40, 2);
            t.IsTrue(!p.zoomIn && p.zoomOut, "3rd press starts 1st zoomOut pulse");
            p = ads.update(false, false, 1.49, 2);
            t.IsTrue(!p.zoomIn && !p.zoomOut, "gap between zoomOut pulses");
            p = ads.update(false, false, 1.56, 2);
            t.IsTrue(!p.zoomIn && p.zoomOut, "2nd zoomOut pulse fires");
            p = ads.update(false, false, 1.65, 2);
            t.IsTrue(!p.zoomIn && !p.zoomOut, "back at level 0 idle");

            // 1-level toggle mode: press 1 -> zoomIn, press 2 -> single zoomOut.
            p = ads.update(true, false, 2.00, 1);
            t.IsTrue(p.zoomIn && !p.zoomOut, "1-level 1st press zoomIn");
            ads.update(false, false, 2.10, 1);
            p = ads.update(true, false, 2.20, 1);
            t.IsTrue(!p.zoomIn && p.zoomOut, "1-level 2nd press zoomOut");
            p = ads.update(false, false, 2.35, 1);
            t.IsTrue(!p.zoomIn && !p.zoomOut, "1-level no 2nd zoomOut pulse");

            // Hold mode: press -> zoomIn, release -> zoomOut.
            ads.reset();
            p = ads.update(true, true, 3.00, 2);
            t.IsTrue(p.zoomIn && !p.zoomOut, "hold press pulses zoomIn");
            p = ads.update(false, true, 3.20, 2);
            t.IsTrue(!p.zoomIn && p.zoomOut, "hold release pulses zoomOut");

            ads.reset();
            p = ads.update(false, false, 3.21, 2);
            t.IsTrue(!p.zoomIn && !p.zoomOut, "reset clears active pulse");
        });

        tc.Run("CrouchTapPulse emits short tap on rising edge only", [](TestCase &t)
        {
            ps2_pccontrols::CrouchTapPulse crouch;
            t.IsTrue(!crouch.update(false, 1.00), "idle stays false");
            t.IsTrue(crouch.update(true, 1.00), "rising edge activates tap");
            t.IsTrue(crouch.update(true, 1.03), "tap stays active within kCrouchTapSec");
            t.IsTrue(!crouch.update(true, 1.08), "holding C stops pulsing so character does not go prone");
            t.IsTrue(!crouch.update(false, 1.10), "release stays false");
            t.IsTrue(crouch.update(true, 1.20), "next press emits new tap");
            crouch.reset();
            t.IsTrue(!crouch.update(false, 1.21), "reset clears active tap");
        });

        tc.Run("CameraShoulder cycles, parses and persists the shared mode", [](TestCase &t)
        {
            using ps2_pccontrols::CameraShoulder;
            t.IsTrue(ps2_pccontrols::cycleCameraShoulder(CameraShoulder::Center) == CameraShoulder::Right, "C->R");
            t.IsTrue(ps2_pccontrols::cycleCameraShoulder(CameraShoulder::Right) == CameraShoulder::Left, "R->L");
            t.IsTrue(ps2_pccontrols::cycleCameraShoulder(CameraShoulder::Left) == CameraShoulder::Center, "L->C");

            t.IsTrue(ps2_pccontrols::parseCameraShoulder("right") == CameraShoulder::Right, "parse right");
            t.IsTrue(ps2_pccontrols::parseCameraShoulder("L") == CameraShoulder::Left, "parse L");
            t.IsTrue(ps2_pccontrols::parseCameraShoulder(nullptr) == CameraShoulder::Center, "parse null -> Center");
            t.IsTrue(std::fabs(ps2_pccontrols::parseCameraOffset(nullptr) - 8.0f) < 1e-5f, "default offset 8");
            t.IsTrue(std::fabs(ps2_pccontrols::parseCameraOffset("30") - 30.0f) < 1e-5f, "parse offset 30");

            ps2_pccontrols::SharedPaceState shared;
            ps2_pccontrols::initSharedShoulder(shared, "right");
            CameraShoulder mode = CameraShoulder::Center;
            double changedAt = 0.0;
            ps2_pccontrols::getSharedShoulder(shared, mode, changedAt);
            t.IsTrue(mode == CameraShoulder::Right, "initSharedShoulder sets Right");
            ps2_pccontrols::cycleSharedShoulder(shared, 5.0);
            ps2_pccontrols::getSharedShoulder(shared, mode, changedAt);
            t.IsTrue(mode == CameraShoulder::Left && std::fabs(changedAt - 5.0) < 1e-6, "cycleSharedShoulder moves R->L");
        });

        tc.Run("CameraShoulder shifts only the local camera x handed to the guest", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(0x1000u, 0u);
            constexpr uint32_t kVec = 0x100u;
            const float original[3] = {1.0f, 19.0f, -22.0f};
            auto shifted = [&](float shift, uint32_t guestAddr)
            {
                std::memcpy(&rdram[kVec], original, sizeof(original));
                const bool ok = ps2_pccontrols::offsetCameraLocalX(rdram.data(), rdram.size(), guestAddr, shift);
                float out[3] = {};
                std::memcpy(out, &rdram[kVec], sizeof(out));
                t.IsTrue(out[1] == original[1] && out[2] == original[2], "height and distance untouched");
                return std::make_pair(ok, out[0]);
            };

            t.IsTrue(shifted(10.0f, kVec) == std::make_pair(true, 11.0f), "positive shift is added");
            t.IsTrue(shifted(-10.0f, kVec) == std::make_pair(true, -9.0f), "negative shift is added");
            t.IsTrue(shifted(10.0f, 0x80000000u | kVec).second == 11.0f, "KSEG0 alias resolves");
            t.IsTrue(!shifted(10.0f, 0x70000000u).first, "scratchpad address is rejected");
            t.IsTrue(!shifted(10.0f, 0xFFEu).first, "out of range address is rejected");

            using ps2_pccontrols::CameraShoulder;
            t.IsTrue(ps2_pccontrols::shoulderTargetX(CameraShoulder::Right, 8.0f) == 8.0f, "Right target");
            t.IsTrue(ps2_pccontrols::shoulderTargetX(CameraShoulder::Left, 8.0f) == -8.0f, "Left target");
            t.IsTrue(ps2_pccontrols::shoulderTargetX(CameraShoulder::Center, 8.0f) == 0.0f, "Center target");
        });

        tc.Run("ShoulderGlide eases into the new shoulder without overshoot or jumps", [](TestCase &t)
        {
            constexpr float kDt = 1.0f / 30.0f;
            ps2_pccontrols::ShoulderGlide glide;
            t.IsTrue(glide.advance(8.0f, kDt, 0.35f) == 8.0f, "first frame snaps, no slide at load");

            float previous = 8.0f, biggestStep = 0.0f, firstStep = 0.0f;
            for (int frame = 0; frame < 11; ++frame)
            {
                const float x = glide.advance(-8.0f, kDt, 0.35f);
                t.IsTrue(x < previous && x >= -8.0f, "moves one way and never passes the target");
                if (frame == 0)
                    firstStep = previous - x;
                biggestStep = std::max(biggestStep, previous - x);
                previous = x;
            }
            t.IsTrue(previous < -7.5f, "settled about 0.35 s later");
            t.IsTrue(firstStep < biggestStep && biggestStep < 4.0f, "starts soft, no single-frame jump");

            ps2_pccontrols::ShoulderGlide turned;
            turned.advance(0.0f, kDt, 0.35f);
            const float outbound = turned.advance(8.0f, kDt, 0.35f);
            const float reversed = turned.advance(-8.0f, kDt, 0.35f);
            t.IsTrue(std::fabs(reversed - outbound) < 2.0f, "reversing mid-way keeps momentum, no jerk");

            ps2_pccontrols::ShoulderGlide frozen;
            frozen.advance(0.0f, kDt, 0.35f);
            t.IsTrue(frozen.advance(8.0f, 0.0f, 0.35f) == 0.0f, "paused game does not move");
            t.IsTrue(frozen.advance(8.0f, std::nanf(""), 0.35f) == 0.0f, "bad dt is ignored");
            t.IsTrue(frozen.advance(8.0f, kDt, 0.0f) == 8.0f, "zero seconds means instant");
        });

        tc.Run("parseCameraGlide defaults, accepts zero and clamps", [](TestCase &t)
        {
            t.IsTrue(ps2_pccontrols::parseCameraGlide(nullptr) == 0.35f, "default");
            t.IsTrue(ps2_pccontrols::parseCameraGlide("abc") == 0.35f, "garbage falls back");
            t.IsTrue(ps2_pccontrols::parseCameraGlide("0") == 0.0f, "instant");
            t.IsTrue(ps2_pccontrols::parseCameraGlide("9") == 2.0f, "clamped to 2 s");
        });

        tc.Run("adsMouseScale and HoldMinPulse scale ADS sensitivity and hold FireMode", [](TestCase &t)
        {
            t.IsTrue(std::fabs(ps2_pccontrols::parseAdsSensScale(nullptr) - 0.50f) < 1e-5f, "default ADS sens 0.50");
            t.IsTrue(std::fabs(ps2_pccontrols::parseAdsSensScale("0.01") - 0.10f) < 1e-5f, "clamped min 0.10");
            t.IsTrue(std::fabs(ps2_pccontrols::adsMouseScale(0) - 1.0f) < 1e-5f, "level 0 -> 1.0");
            t.IsTrue(std::fabs(ps2_pccontrols::adsMouseScale(1) - 0.50f) < 1e-5f, "level 1 -> 0.50");
            t.IsTrue(std::fabs(ps2_pccontrols::adsMouseScale(2) - 0.25f) < 1e-5f, "level 2 -> 0.25");
            t.IsTrue(std::fabs(ps2_pccontrols::adsMouseScale(1, 0.60f) - 0.60f) < 1e-5f, "custom lv1");
            t.IsTrue(std::fabs(ps2_pccontrols::adsMouseScale(2, 0.60f) - 0.30f) < 1e-5f, "custom lv2");

            ps2_pccontrols::HoldMinPulse fireMode;
            t.IsTrue(!fireMode.update(false, 1.00, 0.35), "idle false");
            t.IsTrue(fireMode.update(true, 1.00, 0.35), "tap starts hold");
            t.IsTrue(fireMode.update(false, 1.20, 0.35), "stays held after early release within 0.35s");
            t.IsTrue(!fireMode.update(false, 1.36, 0.35), "releases after 0.35s");
            t.IsTrue(fireMode.update(true, 2.00, 0.35), "new press");
            t.IsTrue(fireMode.update(true, 2.50, 0.35), "holding longer stays true");
            fireMode.reset();
            t.IsTrue(!fireMode.update(false, 2.51, 0.35), "reset clears hold");

            ps2_pccontrols::HoldMinPulse fireTrig;
            t.IsTrue(fireTrig.update(true, 1.00, ps2_pccontrols::kFireTapMinSec), "fast click starts 50ms latch");
            t.IsTrue(fireTrig.update(false, 1.01, ps2_pccontrols::kFireTapMinSec), "stays active at 10ms after release");
            t.IsTrue(!fireTrig.update(false, 1.06, ps2_pccontrols::kFireTapMinSec), "releases after 50ms");
        });
    });
}
