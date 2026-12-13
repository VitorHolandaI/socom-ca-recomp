#include "MiniTest.h"
#include "runtime/ps2_memory.h"

namespace
{
    constexpr uint32_t kDispfb1 = 0x12000070u;
}

void register_ps2_display_flips_tests()
{
    MiniTest::Case("PS2DisplayFlips", [](TestCase &tc)
    {
        tc.Run("swaps between two polls are all counted", [](TestCase &t)
        {
            PS2Memory mem;
            mem.initialize();
            const uint64_t before = mem.displayFlips.count();
            mem.write64(kDispfb1, 0x1400u);
            mem.write64(kDispfb1, 0x1446u);
            mem.write64(kDispfb1, 0x1400u);
            t.Equals(mem.displayFlips.count() - before, static_cast<uint64_t>(3), "A, B, A");
        });

        tc.Run("rewriting the shown buffer is not a swap", [](TestCase &t)
        {
            PS2Memory mem;
            mem.initialize();
            mem.write64(kDispfb1, 0x1400u);
            const uint64_t before = mem.displayFlips.count();
            mem.write64(kDispfb1, 0x1400u);
            mem.write32(kDispfb1, 0x1400u);
            t.Equals(mem.displayFlips.count(), before, "same value");
            mem.write32(kDispfb1, 0x1446u);
            t.Equals(mem.displayFlips.count(), before + 1u, "32-bit write swaps too");
        });
    });
}
