#include "MiniTest.h"
#include "runtime/ps2_widescreen.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace
{
    float readAspect(const std::vector<uint8_t> &rdram, uint32_t addr)
    {
        float v = 0.0f;
        std::memcpy(&v, &rdram[addr], sizeof(v));
        return v;
    }
}

void register_ps2_widescreen_tests()
{
    MiniTest::Case("PS2Widescreen", [](TestCase &tc)
    {
        tc.Run("force writes SOCOM's anamorphic factor only over the 4:3 value", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(0x800000u, 0u);
            ps2_widescreen::forceWide(rdram.data(), rdram.size());
            t.IsTrue(readAspect(rdram, ps2_widescreen::kAspectGlobals[0]) == 0.0f, "uninitialised memory untouched");
            t.IsTrue(!ps2_widescreen::gameIsWide(rdram.data(), rdram.size()), "zero is not widescreen");

            const float full = 1.0f;
            for (const uint32_t addr : ps2_widescreen::kAspectGlobals)
                std::memcpy(&rdram[addr], &full, sizeof(full));
            t.IsTrue(!ps2_widescreen::gameIsWide(rdram.data(), rdram.size()), "1.0 is Full Screen");
            ps2_widescreen::forceWide(rdram.data(), rdram.size());
            for (const uint32_t addr : ps2_widescreen::kAspectGlobals)
                t.IsTrue(readAspect(rdram, addr) == 0.75f, "both globals become 0.75");
            t.IsTrue(ps2_widescreen::gameIsWide(rdram.data(), rdram.size()), "0.75 is Wide Screen");
            t.IsTrue(!ps2_widescreen::gameIsWide(rdram.data(), 16u), "short buffer is not widescreen");
        });

        tc.Run("PS2X_WIDESCREEN is off when unset, empty or 0", [](TestCase &t)
        {
            t.IsTrue(!ps2_widescreen::requested(nullptr) && !ps2_widescreen::requested("") &&
                         !ps2_widescreen::requested("0"),
                     "off values");
            t.IsTrue(ps2_widescreen::requested("1"), "1 turns it on");
        });

        tc.Run("presentRect keeps the framebuffer shape in 4:3 and uses 16:9 when wide", [](TestCase &t)
        {
            const auto full = ps2_widescreen::presentRect(1920.0f, 1080.0f, 640.0f, 448.0f, false);
            t.IsTrue(std::fabs(full.height - 1080.0f) < 0.01f && std::fabs(full.width - 1080.0f * 640.0f / 448.0f) < 0.01f,
                     "4:3 mode is the old letterbox");
            const auto wide = ps2_widescreen::presentRect(1920.0f, 1080.0f, 640.0f, 448.0f, true);
            t.IsTrue(std::fabs(wide.width - 1920.0f) < 0.01f && std::fabs(wide.height - 1080.0f) < 0.01f &&
                         wide.x == 0.0f && wide.y == 0.0f,
                     "wide mode fills a 16:9 screen");
            const auto tall = ps2_widescreen::presentRect(800.0f, 800.0f, 640.0f, 448.0f, true);
            t.IsTrue(std::fabs(tall.height - 450.0f) < 0.01f && std::fabs(tall.y - 175.0f) < 0.01f, "bars above and below");
        });
    });
}
