#include "MiniTest.h"
#include "ps2_vif1_random_blocks.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu_gs_channel.h"

extern void ps2Vif1ClearStalledState();

#include <atomic>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
    using namespace vif1test;

    constexpr uint32_t kVifStat = 0x10003C00u;
    constexpr uint32_t kVifFbrst = 0x10003C10u;
    constexpr uint32_t kVifMark = 0x10003C30u;
    constexpr uint32_t kStallBit = 1u << 11;
    constexpr uint32_t kIrq = 0x80000000u;
    constexpr uint32_t kVif1Fifo = 0x10005000u;

    bool throwsOnFence(VuGsChannel &channel)
    {
        try
        {
            channel.fence();
        }
        catch (const std::runtime_error &)
        {
            return true;
        }
        return false;
    }

    struct Vif1Rig
    {
        PS2Memory mem;
        std::vector<uint32_t> causes;

        // The stalled tail is process wide: only one rig may be in use at a time.
        explicit Vif1Rig(bool threaded)
        {
            ps2Vif1ClearStalledState();
            mem.initialize();
            mem.setVu1Threaded(threaded);
        }

        void send(const VifWords &words)
        {
            mem.processVIF1Data(reinterpret_cast<const uint8_t *>(words.data()),
                                static_cast<uint32_t>(words.size() * 4u));
            for (const uint32_t cause : mem.consumeCompletedDmacCauses())
                causes.push_back(cause);
        }

        void resume()
        {
            mem.writeIORegister(kVifFbrst, 0x8u);
            for (const uint32_t cause : mem.consumeCompletedDmacCauses())
                causes.push_back(cause);
        }

        std::vector<uint8_t> vu1Data()
        {
            mem.syncVu1Worker();
            return {mem.getVU1Data(), mem.getVU1Data() + PS2_VU1_DATA_SIZE};
        }
    };

    VifWords unpackOneQword(uint32_t address, uint32_t value)
    {
        return {(0x6Cu << 24) | (1u << 16) | address, value, value + 1u, value + 2u, value + 3u};
    }

    std::vector<VifWords> randomStream(uint32_t seed, size_t blockCount)
    {
        std::mt19937 random(seed);
        uint32_t cycle = 0x0101u;
        std::vector<VifWords> blocks;
        blocks.push_back({(VIF_STCYCL << 24) | cycle});
        for (size_t block = 0u; block < blockCount; ++block)
        {
            VifWords words;
            for (uint32_t command = 1u + random() % 6u; command != 0u; --command)
                appendRandomCommand(words, random, cycle);
            blocks.push_back(std::move(words));
        }
        return blocks;
    }

    struct Vif1Outcome
    {
        std::vector<bool> stalls;
        std::vector<uint32_t> causes;
        std::vector<uint8_t> vu1Data;
        std::vector<uint8_t> registers;
    };

    // Every third seed never cancels the stall, so the tail keeps growing.
    Vif1Outcome runStream(uint32_t seed, bool threaded)
    {
        Vif1Rig rig(threaded);
        Vif1Outcome outcome;
        for (const VifWords &block : randomStream(seed, 300u))
        {
            rig.send(block);
            outcome.stalls.push_back(rig.mem.vif1Stalled());
            if (rig.mem.vif1Stalled() && seed % 3u != 0u)
                rig.resume();
        }
        outcome.vu1Data = rig.vu1Data();
        outcome.causes = rig.causes;
        const uint8_t *registers = reinterpret_cast<const uint8_t *>(&rig.mem.vif1_regs);
        outcome.registers.assign(registers, registers + sizeof(rig.mem.vif1_regs));
        return outcome;
    }
}

void register_ps2_vif1_async_tests()
{
    MiniTest::Case("PS2Vif1Async", [](TestCase &tc)
    {
        tc.Run("the EE sees a stall before the worker is waited for", [](TestCase &t)
        {
            Vif1Rig rig(true);
            rig.send({kIrq | (VIF_NOP << 24), (VIF_MARK << 24) | 0x1234u});

            t.IsTrue(rig.mem.vif1Stalled(), "stall must be known right away");
            t.Equals(rig.causes.size(), static_cast<size_t>(1), "one INTC_VIF1 cause");
            t.Equals(rig.mem.readIORegister(kVifMark), 0u, "tail must not run");
            t.IsTrue((rig.mem.readIORegister(kVifStat) & kStallBit) != 0u, "STAT.INT");

            rig.resume();
            t.IsFalse(rig.mem.vif1Stalled(), "STC clears the stall");
            t.Equals(rig.mem.readIORegister(kVifMark), 0x1234u, "tail runs after STC");
        });

        tc.Run("a register read waits for the queued blocks", [](TestCase &t)
        {
            Vif1Rig rig(true);
            rig.send({(VIF_MARK << 24) | 0x0042u});
            t.Equals(rig.mem.readIORegister(kVifMark), 0x0042u, "MARK");
        });

        tc.Run("the caller may reuse its buffer right after sending", [](TestCase &t)
        {
            Vif1Rig rig(true);
            VifWords words = unpackOneQword(4u, 100u);
            rig.send(words);
            std::fill(words.begin(), words.end(), 0u);

            uint32_t first = 0u;
            const std::vector<uint8_t> data = rig.vu1Data();
            std::memcpy(&first, data.data() + 4u * 16u, sizeof(first));
            t.Equals(first, 100u, "the worker must own a copy");
        });

        tc.Run("an EE read of VU1 memory waits for the worker", [](TestCase &t)
        {
            Vif1Rig rig(true);
            rig.send(unpackOneQword(2u, 7u));
            t.Equals(rig.mem.read32(PS2_VU1_DATA_BASE + 2u * 16u), 7u, "VU1 data word");
        });

        tc.Run("the predictor restarts from the registers after a wait", [](TestCase &t)
        {
            Vif1Rig rig(true);
            rig.send({(VIF_STCYCL << 24) | 0x0401u}); // one source for four writes
            rig.mem.syncVu1Worker();
            rig.send({(0x6Cu << 24) | (4u << 16), 1u, 2u, 3u, 4u, kIrq | (VIF_NOP << 24)});
            t.IsTrue(rig.mem.vif1Stalled(), "stall after the short UNPACK");
            rig.mem.syncVu1Worker();
        });

        tc.Run("an empty MFIFO does not break the batch", [](TestCase &t)
        {
            Vif1Rig rig(true);
            rig.send({(VIF_MARK << 24) | 1u});
            const uint64_t before = rig.mem.vu1CommandsPosted();
            for (int drain = 0; drain < 100; ++drain)
                rig.mem.fireMfifoEmpty();
            t.Equals(rig.mem.vu1CommandsPosted(), before, "no command per empty MFIFO");
            rig.mem.syncVu1Worker();
        });

        tc.Run("random streams match the serial VIF1", [](TestCase &t)
        {
            for (uint32_t seed = 1u; seed <= 40u; ++seed)
            {
                const Vif1Outcome serial = runStream(seed, false);
                const Vif1Outcome threaded = runStream(seed, true);
                const std::string label = " (seed " + std::to_string(seed) + ")";
                t.IsTrue(threaded.stalls == serial.stalls, "stall state" + label);
                t.IsTrue(threaded.vu1Data == serial.vu1Data, "VU1 data memory" + label);
                t.IsTrue(threaded.causes == serial.causes, "interrupt causes" + label);
                t.IsTrue(threaded.registers == serial.registers, "VIF1 registers" + label);
            }
        });

        tc.Run("a VIF1 FIFO write reaches the worker at once", [](TestCase &t)
        {
            Vif1Rig rig(true);
            const uint64_t before = rig.mem.vu1CommandsPosted();
            rig.mem.write128(kVif1Fifo, _mm_set_epi32(0, 0, 0, (VIF_MARK << 24) | 5));
            t.IsTrue(rig.mem.vu1CommandsPosted() > before, "FIFO data left in the batch");
            rig.mem.syncVu1Worker();
        });

        tc.Run("a 64-bit VIF1 register read waits for the worker", [](TestCase &t)
        {
            Vif1Rig rig(true);
            for (uint32_t block = 0u; block < 4000u; ++block)
                rig.send(unpackOneQword(block % 512u, block));
            rig.mem.read64(kVifStat);
            uint32_t last = 0u; // const view: reading must not be what syncs
            std::memcpy(&last, std::as_const(rig.mem).getVU1Data() + (3999u % 512u) * 16u, 4u);
            t.Equals(last, 3999u, "worker still busy after read64");
            rig.mem.syncVu1Worker();
        });

        tc.Run("a failed command stops the ones queued behind it", [](TestCase &t)
        {
            VuGsChannel channel;
            std::atomic<int> ran{0};
            channel.post([] { throw std::runtime_error("boom"); });
            channel.post([&ran] { ++ran; });
            t.IsTrue(throwsOnFence(channel), "fence rethrows the failure");
            t.Equals(ran.load(), 0, "nothing runs on top of a failed command");
            channel.post([&ran] { ++ran; });
            channel.fence();
            t.Equals(ran.load(), 1, "the channel recovers after the report");
        });

        tc.Run("initialize drains pending work before freeing memory", [](TestCase &t)
        {
            Vif1Rig rig(true);
            std::vector<bool> memoryAlive;
            rig.mem.setGifPacketCallback([&](const uint8_t *, uint32_t)
                                         { memoryAlive.push_back(rig.mem.getVU1Data() != nullptr); });
            rig.send({(VIF_DIRECT << 24) | 1u, 1u, 2u, 3u, 4u});
            rig.mem.initialize();
            t.Equals(memoryAlive.size(), static_cast<size_t>(1), "the packet was drained");
            t.IsTrue(memoryAlive.size() == 1u && memoryAlive[0], "drained after the free");
        });

        tc.Run("batched ordered commands keep the order and wake the worker less", [](TestCase &t)
        {
            std::vector<uint8_t> seen[2];
            uint64_t posted[2] = {0u, 0u};
            for (int batched = 0; batched < 2; ++batched)
            {
                Vif1Rig rig(true);
                rig.mem.setVu1Batching(batched == 1);
                rig.mem.setGifPacketCallback([&seen, batched](const uint8_t *data, uint32_t)
                                             { seen[batched].push_back(data[0]); });
                for (uint8_t round = 0u; round < 50u; ++round)
                {
                    rig.send({(VIF_DIRECT << 24) | 1u, round, 0u, 0u, 0u});
                    const uint8_t path3[16] = {static_cast<uint8_t>(200u + round)};
                    rig.mem.submitGifPacket(GifPathId::Path3, path3, sizeof(path3));
                }
                rig.mem.syncVu1Worker();
                posted[batched] = rig.mem.vu1CommandsPosted();
            }
            t.Equals(seen[1].size(), static_cast<size_t>(100), "all packets");
            t.IsTrue(seen[0] == seen[1], "same order as unbatched");
            t.IsTrue(posted[1] * 4u < posted[0], "far fewer wake-ups");
        });

        tc.Run("PATH2 and PATH3 packets keep the submission order", [](TestCase &t)
        {
            std::vector<uint8_t> seen[2];
            for (int threaded = 0; threaded < 2; ++threaded)
            {
                Vif1Rig rig(threaded == 1);
                rig.mem.setGifPacketCallback([&seen, threaded](const uint8_t *data, uint32_t)
                                             { seen[threaded].push_back(data[0]); });
                for (uint8_t round = 0u; round < 50u; ++round)
                {
                    rig.send({(VIF_DIRECT << 24) | 1u, round, 0u, 0u, 0u});
                    const uint8_t path3[16] = {static_cast<uint8_t>(200u + round)};
                    rig.mem.submitGifPacket(GifPathId::Path3, path3, sizeof(path3));
                }
                rig.mem.syncVu1Worker();
            }
            t.Equals(seen[1].size(), static_cast<size_t>(100), "all packets");
            t.IsTrue(seen[0] == seen[1], "same order as serial");
        });
    });
}
