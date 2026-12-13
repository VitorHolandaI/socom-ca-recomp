#include "MiniTest.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vif1_stall_scan.h"
#include "ps2_vif1_random_blocks.h"

#include <algorithm>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace
{
    using namespace vif1test;

    // Runs one block through the real VIF1 and returns where it stalled.
    std::optional<uint32_t> runRealBlock(PS2Memory &mem, const uint8_t *data, uint32_t size)
    {
        mem.processVIF1Data(data, size);
        if ((mem.vif1_regs.stat & (1u << 11)) == 0u)
            return std::nullopt;
        const uint32_t consumed = size - static_cast<uint32_t>(ps2Vif1StalledTailSize());
        ps2Vif1ClearStalledState();
        mem.vif1_regs.stat &= ~(1u << 11);
        return consumed;
    }
}

void register_ps2_vif1_stall_tests()
{
    MiniTest::Case("PS2Vif1Stall", [](TestCase &tc)
    {
        tc.Run("scan predicts every stall of the real VIF1", [](TestCase &t)
        {
            PS2Memory mem;
            GS gs;
            t.IsTrue(mem.initialize(), "memory should initialize");
            gs.init(mem.getGSVRAM(), static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &mem.gs());
            ps2Vif1ClearStalledState();
            Vif1ScanState state;
            std::mt19937 random(0x56494631u);
            uint32_t cycle = 0u;
            size_t mismatches = 0u;
            size_t stalls = 0u;
            for (int stream = 0; stream < 4000; ++stream)
            {
                VifWords words;
                for (uint32_t count = 1u + random() % 8u; count != 0u; --count)
                    appendRandomCommand(words, random, cycle);
                // Cuts the stream anywhere, so commands and DIRECT data get split.
                const size_t cut = random() % 3u == 0u ? random() % (words.size() + 1u) : words.size();
                const uint8_t *bytes = reinterpret_cast<const uint8_t *>(words.data());
                for (const auto &[begin, end] : {std::pair{size_t{0}, cut}, std::pair{cut, words.size()}})
                {
                    if (begin == end)
                        continue;
                    const uint32_t size = static_cast<uint32_t>((end - begin) * 4u);
                    const auto predicted = scanVif1Block(state, bytes + begin * 4u, size);
                    const auto actual = runRealBlock(mem, bytes + begin * 4u, size);
                    mismatches += predicted != actual ? 1u : 0u;
                    stalls += actual ? 1u : 0u;
                    // A stall discards the tail above, so both sides resync.
                    state.cycle = mem.vif1_regs.cycle;
                    cycle = mem.vif1_regs.cycle;
                }
            }
            t.IsTrue(stalls > 500u, "streams must stall often, got " + std::to_string(stalls));
            t.Equals(mismatches, static_cast<size_t>(0u),
                     "mismatched blocks=" + std::to_string(mismatches));
        });
    });
}
