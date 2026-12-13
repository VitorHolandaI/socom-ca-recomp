#include "MiniTest.h"
#include "runtime/ps2_target_fps.h"
#include <vector>

void register_ps2_target_fps_tests()
{
    MiniTest::Case("PS2TargetFps", [](TestCase &tc)
    {
        tc.Run("replaces only the game's default of 30", [](TestCase &t)
        {
            std::vector<uint8_t> ram(ps2_target_fps::kTargetAddress + 4u, 0u);
            int32_t word = 0;
            ps2_target_fps::apply(ram.data(), ram.size(), 60);
            std::memcpy(&word, ram.data() + ps2_target_fps::kTargetAddress, 4);
            t.Equals(word, 0, "not loaded yet: left alone");
            word = 30;
            std::memcpy(ram.data() + ps2_target_fps::kTargetAddress, &word, 4);
            ps2_target_fps::apply(ram.data(), ram.size(), 60);
            std::memcpy(&word, ram.data() + ps2_target_fps::kTargetAddress, 4);
            t.Equals(word, 60, "raised");
        });

        tc.Run("accepts 30 to 60 and rejects the rest", [](TestCase &t)
        {
            t.IsFalse(ps2_target_fps::parse(nullptr).has_value(), "unset");
            t.Equals(*ps2_target_fps::parse("60"), 60, "sixty");
            for (const char *bad : {"abc", "120", "29", "60x"})
            {
                bool threw = false;
                try { ps2_target_fps::parse(bad); }
                catch (const std::invalid_argument &) { threw = true; }
                t.IsTrue(threw, bad);
            }
        });
    });
}
