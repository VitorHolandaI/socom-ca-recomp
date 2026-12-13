#include "MiniTest.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/ps2_vu_gs_channel.h"

#include <cstdint>
#include <atomic>
#include <thread>
#include <vector>

namespace
{
    struct SeenPacket
    {
        uint8_t first;
        uint32_t size;
        bool operator==(const SeenPacket &o) const { return first == o.first && size == o.size; }
    };

    struct ArbiterRig
    {
        GifArbiter arbiter;
        std::vector<SeenPacket> seen;
        std::vector<std::thread::id> threads;

        explicit ArbiterRig(bool gsThreaded)
        {
            arbiter.setProcessPacketFn([this](const uint8_t *data, uint32_t size)
                                       {
                                           seen.push_back({data[0], size});
                                           threads.push_back(std::this_thread::get_id());
                                       });
            arbiter.setGsThreaded(gsThreaded);
        }

        void submit(GifPathId path, uint8_t tag, uint32_t size = 16u)
        {
            std::vector<uint8_t> bytes(size, 0u);
            bytes[0] = tag;
            arbiter.submit(path, bytes.data(), size);
        }
    };

    // Mixes the three paths so the priority sort has real work to do.
    void feedMixedPaths(ArbiterRig &rig, uint32_t rounds)
    {
        for (uint32_t round = 0u; round < rounds; ++round)
        {
            const uint8_t base = static_cast<uint8_t>(round * 3u);
            rig.submit(GifPathId::Path3, base);
            rig.submit(GifPathId::Path2, static_cast<uint8_t>(base + 1u), 32u);
            rig.submit(GifPathId::Path1, static_cast<uint8_t>(base + 2u), 48u);
            rig.arbiter.drain();
        }
    }
}

void register_ps2_gif_arbiter_tests()
{
    MiniTest::Case("PS2GifArbiter", [](TestCase &tc)
    {
        tc.Run("the GS thread sees packets in the serial order", [](TestCase &t)
        {
            ArbiterRig serial(false);
            ArbiterRig threaded(true);
            feedMixedPaths(serial, 200u);
            feedMixedPaths(threaded, 200u);
            threaded.arbiter.fence();
            t.Equals(threaded.seen.size(), static_cast<size_t>(600), "all packets");
            t.IsTrue(serial.seen == threaded.seen, "same order and sizes");
        });

        tc.Run("the GS thread processes off the calling thread", [](TestCase &t)
        {
            ArbiterRig rig(true);
            feedMixedPaths(rig, 4u);
            rig.arbiter.fence();
            bool offThread = !rig.threads.empty();
            for (const std::thread::id id : rig.threads)
                offThread = offThread && id != std::this_thread::get_id();
            t.IsTrue(offThread, "ran on the worker");
        });

        tc.Run("a small pending batch is delivered by fence", [](TestCase &t)
        {
            ArbiterRig rig(true);
            rig.submit(GifPathId::Path3, 7u);
            rig.arbiter.drain();
            rig.arbiter.fence();
            t.Equals(rig.seen.size(), static_cast<size_t>(1), "one packet");
            rig.arbiter.fence();
            t.Equals(rig.seen.size(), static_cast<size_t>(1), "fence is idempotent");
        });

        tc.Run("a deep queue lets the producer run ahead of a stalled worker", [](TestCase &t)
        {
            VuGsChannel channel(2048u);
            std::atomic<bool> release{false};
            channel.post([&release] { while (!release.load()) std::this_thread::yield(); });
            for (int i = 0; i < 1000; ++i)
                channel.post([] {}); // would block forever with the default 256
            release = true;
            channel.fence();
            t.Equals(channel.posted(), static_cast<uint64_t>(1001), "all posted");
        });

        tc.Run("serial mode still processes inside drain", [](TestCase &t)
        {
            ArbiterRig rig(false);
            rig.submit(GifPathId::Path3, 1u);
            rig.arbiter.drain();
            t.Equals(rig.seen.size(), static_cast<size_t>(1), "no fence needed");
            t.IsTrue(rig.threads[0] == std::this_thread::get_id(), "same thread");
        });

        tc.Run("turning the GS thread off delivers what was pending", [](TestCase &t)
        {
            ArbiterRig rig(true);
            rig.submit(GifPathId::Path3, 9u);
            rig.arbiter.drain();
            rig.arbiter.setGsThreaded(false);
            t.Equals(rig.seen.size(), static_cast<size_t>(1), "delivered");
        });
    });
}
