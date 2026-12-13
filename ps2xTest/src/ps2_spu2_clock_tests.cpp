#include "ps2_spu2_test_support.h"
#include "emulator/core/iop_spu2_clock.h"
#include "ps2x/iop/iop_host.h"

#include <cstring>
#include <vector>

using namespace ps2x::iop::detail;

namespace
{
    class RecordingFrameSink final : public ps2x::iop::AudioFrameSink
    {
    public:
        void submitFrames(const int16_t *interleaved, size_t frames) override
        {
            samples.insert(samples.end(), interleaved, interleaved + frames * 2u);
        }

        std::vector<int16_t> samples;
    };

    constexpr uint64_t kCyclesPerFrame = IopSpu2::kIopCyclesPerFrame;

    // Core 1 streaming `chunks` chunks of a constant level from `iopRam`.
    void startStream(IopSpu2 &spu2, std::vector<uint8_t> &iopRam, uint32_t chunks)
    {
        std::vector<int16_t> pcm(chunks * 512u, 1200);
        std::memcpy(iopRam.data(), pcm.data(), pcm.size() * 2u);
        const uint32_t core1 = spu2reg::kCoreVolumeStride;
        spu2.write16(0x400u + spu2reg::kAutoDmaControl, 2u);
        spu2.write16(0x400u + spu2reg::kMixerEnable, 0x00C0u);
        spu2.write16(spu2reg::kInputVolume + core1, 0x7FFFu);
        spu2.write16(spu2reg::kInputVolume + core1 + 2u, 0x7FFFu);
        spu2.write16(spu2reg::kMasterVolume + core1, 0x3FFFu);
        spu2.write16(spu2reg::kMasterVolume + core1 + 2u, 0x3FFFu);
        (void)spu2.startDma(1u, iopRam, 0u, chunks * 1024u, true);
    }
}

void spu2test::clockTests(TestCase &tc)
{
    tc.Run("clock: one frame every 768 IOP cycles reaches the sink", [](TestCase &t)
    {
        IopSpu2 spu2;
        IopSpu2Clock clock;
        RecordingFrameSink sink;
        std::vector<uint8_t> iopRam(8192u);
        startStream(spu2, iopRam, 4u);

        (void)clock.runTo(kCyclesPerFrame - 1u, spu2, &sink);
        t.Equals(sink.samples.size(), static_cast<size_t>(0u), "not a whole frame yet");
        (void)clock.runTo(kCyclesPerFrame * 100u + 5u, spu2, &sink);
        t.Equals(sink.samples.size(), static_cast<size_t>(200u), "100 stereo frames");
        t.IsTrue(sink.samples[150] > 1190 && sink.samples[150] <= 1200, "the stream's level");
        t.Equals(clock.nextStepCycle(), kCyclesPerFrame * (100u + IopSpu2Clock::kFramesPerStep), "next wake");
    });

    tc.Run("clock: it stops at an interrupt so the handler can refill", [](TestCase &t)
    {
        IopSpu2 spu2;
        IopSpu2Clock clock;
        std::vector<uint8_t> iopRam(8192u);
        startStream(spu2, iopRam, 1u);

        // The only chunk is taken on the first frame: the interrupt is due at once.
        const IopSpu2Clock::Interrupts first = clock.runTo(kCyclesPerFrame * 1000u, spu2, nullptr);
        t.IsTrue(first.dma[1] && !first.dma[0] && !first.spu2, "DMA interrupt of core 1");
        t.Equals(clock.nextStepCycle(), kCyclesPerFrame * IopSpu2Clock::kFramesPerStep * 2u,
                 "only one step ran before stopping");
        const IopSpu2Clock::Interrupts rest = clock.runTo(kCyclesPerFrame * 1000u, spu2, nullptr);
        t.IsFalse(rest.any(), "nothing else pending");
        t.Equals(clock.nextStepCycle(), kCyclesPerFrame * (1000u + IopSpu2Clock::kFramesPerStep), "caught up");
    });

    tc.Run("clock: a long gap is dropped instead of replayed", [](TestCase &t)
    {
        IopSpu2 spu2;
        IopSpu2Clock clock;
        RecordingFrameSink sink;
        (void)clock.runTo(kCyclesPerFrame * 480000u, spu2, &sink);
        t.Equals(sink.samples.size(), static_cast<size_t>(IopSpu2Clock::kMaxBacklogFrames * 2u), "at most 0.1 s of frames");
        t.Equals(static_cast<int>(sink.samples[100]), 0, "silence while the chip is idle");
    });
}
