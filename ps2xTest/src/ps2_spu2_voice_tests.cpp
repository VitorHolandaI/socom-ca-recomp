#include "ps2_spu2_test_support.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace ps2x::iop::detail;

namespace
{
    using spu2test::kSampleAddress;

    // Two blocks of a constant 4096: the first marks the loop start, the
    // second carries `endFlags`.
    void uploadTone(IopSpu2 &spu2, uint8_t endFlags)
    {
        std::vector<uint8_t> bytes;
        const auto first = spu2test::adpcmBlock(0x00u, kAdpcmLoopStart, 0x11u);
        const auto second = spu2test::adpcmBlock(0x00u, endFlags, 0x11u);
        bytes.insert(bytes.end(), first.begin(), first.end());
        bytes.insert(bytes.end(), second.begin(), second.end());
        spu2test::upload(spu2, kSampleAddress, bytes);
    }

    // Voice 0 of `core` at native pitch, full envelope, routed to the output.
    void startVoice(IopSpu2 &spu2, uint32_t core, uint16_t left, uint16_t right)
    {
        const uint32_t base = core * 0x400u;
        spu2.write16(base + 0x0u, left);
        spu2.write16(base + 0x2u, right);
        spu2.write16(base + 0x4u, 0x1000u);
        spu2.write16(base + 0x6u, spu2test::kFastAdsr1);
        spu2.write16(base + 0x8u, spu2test::kHoldAdsr2);
        spu2test::writeAddress(spu2, core, spu2reg::kVoiceAddresses, kSampleAddress);
        spu2.write16(base + spu2reg::kVoiceMixDryLeft, 1u);
        spu2.write16(base + spu2reg::kVoiceMixDryRight, 1u);
        spu2.write16(base + spu2reg::kMixerEnable, core == 0u ? 0x0FF0u : 0x0FFCu);
        const uint32_t volumes = spu2reg::kMasterVolume + core * spu2reg::kCoreVolumeStride;
        spu2.write16(volumes, 0x3FFFu);
        spu2.write16(volumes + 2u, 0x3FFFu);
        spu2.write16(base + spu2reg::kKeyOn, 1u);
    }

    uint32_t endFlags(const IopSpu2 &spu2, uint32_t core)
    {
        return spu2.read16(core * 0x400u + spu2reg::kEndFlags) |
               (static_cast<uint32_t>(spu2.read16(core * 0x400u + spu2reg::kEndFlags + 2u)) << 16u);
    }

    bool near(int value, int expected, int tolerance) { return std::abs(value - expected) <= tolerance; }
}

void spu2test::voiceTests(TestCase &tc)
{
    tc.Run("mix: a voice of core 1 reaches the output scaled by its volumes", [](TestCase &t)
    {
        IopSpu2 spu2;
        uploadTone(spu2, kAdpcmLoopEnd | kAdpcmLoopRepeat);
        startVoice(spu2, 1u, 0x3FFFu, 0x2000u);
        std::vector<int16_t> frames(16u * 2u);
        spu2.advance(16u, frames.data());
        t.IsTrue(near(frames[2u * 10u], 4092, 6), "left near full scale of the 4096 tone");
        t.IsTrue(near(frames[2u * 10u + 1u], 2046, 6), "right at half volume");
        t.IsTrue(spu2.busy(), "a sounding voice keeps the chip busy");
    });

    tc.Run("mix: core 0 only reaches the output through core 1's external input", [](TestCase &t)
    {
        IopSpu2 spu2;
        uploadTone(spu2, kAdpcmLoopEnd | kAdpcmLoopRepeat);
        startVoice(spu2, 0u, 0x3FFFu, 0x3FFFu);
        std::vector<int16_t> frames(16u * 2u);
        spu2.advance(8u, frames.data());
        t.Equals(static_cast<int>(frames[2u * 7u]), 0, "nothing while core 1 does not mix it");

        spu2.write16(0x400u + spu2reg::kMixerEnable, 0x000Cu);
        const uint32_t core1 = spu2reg::kCoreVolumeStride;
        spu2.write16(spu2reg::kMasterVolume + core1, 0x3FFFu);
        spu2.write16(spu2reg::kMasterVolume + core1 + 2u, 0x3FFFu);
        spu2.write16(spu2reg::kExternalVolume + core1, 0x7FFFu);
        spu2.write16(spu2reg::kExternalVolume + core1 + 2u, 0x7FFFu);
        spu2.advance(8u, frames.data());
        t.IsTrue(near(frames[2u * 7u], 4090, 8), "heard once core 1 takes the external input");
    });

    tc.Run("loop: END with REPEAT goes back to the loop start and flags ENDX", [](TestCase &t)
    {
        IopSpu2 spu2;
        uploadTone(spu2, kAdpcmLoopEnd | kAdpcmLoopRepeat);
        startVoice(spu2, 1u, 0x3FFFu, 0x3FFFu);
        t.Equals(endFlags(spu2, 1u), 0u, "key on clears ENDX");
        std::vector<int16_t> frames(60u * 2u);
        spu2.advance(60u, frames.data());
        t.Equals(endFlags(spu2, 1u), 1u, "voice 0 passed its end block");
        t.IsTrue(spu2.busy(), "still playing");
        const uint32_t next = spu2test::readAddress(spu2, 1u, spu2reg::kVoiceAddresses + 8u);
        t.IsTrue(next >= kSampleAddress && next < kSampleAddress + kAdpcmBlockWords, "NAX back in the first block");
        t.IsTrue(near(frames[2u * 59u], 4092, 6), "and the tone goes on");
        spu2.write16(0x400u + spu2reg::kEndFlags, 0u);
        t.Equals(endFlags(spu2, 1u), 0u, "writing ENDX clears it");
    });

    tc.Run("loop: END without REPEAT stops the voice", [](TestCase &t)
    {
        IopSpu2 spu2;
        uploadTone(spu2, kAdpcmLoopEnd);
        startVoice(spu2, 1u, 0x3FFFu, 0x3FFFu);
        std::vector<int16_t> frames(60u * 2u);
        spu2.advance(60u, frames.data());
        t.Equals(endFlags(spu2, 1u), 1u, "ENDX set");
        t.Equals(static_cast<int>(spu2.read16(0x400u + 0xAu)), 0, "ENVX at zero");
        t.Equals(static_cast<int>(frames[2u * 59u]), 0, "silence after the end");
        t.IsFalse(spu2.busy(), "nothing left to play");
    });

    tc.Run("key off releases the voice", [](TestCase &t)
    {
        IopSpu2 spu2;
        uploadTone(spu2, kAdpcmLoopEnd | kAdpcmLoopRepeat);
        startVoice(spu2, 1u, 0x3FFFu, 0x3FFFu);
        spu2.advance(8u, nullptr);
        t.IsTrue(spu2.read16(0x400u + 0xAu) > 0x7000u, "ENVX near the top");
        spu2.write16(0x400u + 0x8u, 0u); // release rate 0
        spu2.write16(0x400u + spu2reg::kKeyOff, 1u);
        spu2.advance(4u, nullptr);
        t.Equals(static_cast<int>(spu2.read16(0x400u + 0xAu)), 0, "ENVX at zero");
        t.IsFalse(spu2.busy(), "voice off");
        t.Equals(spu2.activity().line(), std::string("[spu2] kon=1 koff=1 dma_in=0 dma_out=0 dma_n=0@00000 chunks=0 dma_irq=0 irq=0"),
                 "the activity line counts both");
    });

    tc.Run("without a buffer the registers move exactly as with one", [](TestCase &t)
    {
        IopSpu2 heard;
        IopSpu2 silent;
        std::vector<int16_t> frames(70u * 2u);
        for (IopSpu2 *spu2 : {&heard, &silent})
        {
            uploadTone(*spu2, kAdpcmLoopEnd | kAdpcmLoopRepeat);
            startVoice(*spu2, 1u, 0x3FFFu, 0x3FFFu);
        }
        heard.advance(70u, frames.data());
        silent.advance(70u, nullptr);
        t.Equals(endFlags(silent, 1u), endFlags(heard, 1u), "ENDX");
        t.Equals(spu2test::readAddress(silent, 1u, spu2reg::kVoiceAddresses + 8u),
                 spu2test::readAddress(heard, 1u, spu2reg::kVoiceAddresses + 8u), "NAX");
        t.Equals(static_cast<uint32_t>(silent.read16(0x400u + 0xAu)),
                 static_cast<uint32_t>(heard.read16(0x400u + 0xAu)), "ENVX");
    });

    tc.Run("IRQA: a voice reading the address raises the SPU2 interrupt", [](TestCase &t)
    {
        IopSpu2 spu2;
        uploadTone(spu2, kAdpcmLoopEnd | kAdpcmLoopRepeat);
        spu2test::writeAddress(spu2, 0u, spu2reg::kIrqAddress, kSampleAddress + kAdpcmBlockWords);
        spu2.write16(spu2reg::kAttributes, spu2reg::kAttributeIrqEnable);
        startVoice(spu2, 0u, 0u, 0u);
        spu2.advance(20u, nullptr);
        t.IsFalse(spu2.takeSpu2Interrupt(), "not yet: still in the first block");
        spu2.advance(20u, nullptr);
        t.IsTrue(spu2.takeSpu2Interrupt(), "raised on entering the second block");
        t.IsFalse(spu2.takeSpu2Interrupt(), "taken once");
        t.Equals(static_cast<uint32_t>(spu2.read16(spu2reg::kIrqInfo) & 0xCu), 0x4u, "IRQINFO names core 0");
        spu2.write16(spu2reg::kAttributes, 0u);
        t.Equals(static_cast<uint32_t>(spu2.read16(spu2reg::kIrqInfo) & 0xCu), 0u, "disabling clears it");
    });
}

void spu2test::transferTests(TestCase &tc)
{
    tc.Run("DMA: a manual write lands at the transfer address", [](TestCase &t)
    {
        IopSpu2 spu2;
        std::vector<uint8_t> iopRam(4096u);
        for (size_t i = 0u; i < iopRam.size(); ++i)
            iopRam[i] = static_cast<uint8_t>(i * 7u);
        spu2test::writeAddress(spu2, 0u, spu2reg::kTransferAddress, 0x2800u);
        t.IsTrue(spu2.startDma(0u, iopRam, 0x100u, 64u, true) == IopSpu2::DmaOutcome::Completed, "copied at once");
        t.Equals(std::memcmp(spu2.ram().data() + 0x2800u, iopRam.data() + 0x100u, 64u), 0, "bytes in sound RAM");
        t.Equals(spu2test::readAddress(spu2, 0u, spu2reg::kTransferAddress), 0x2820u, "address after 32 words");
        t.IsTrue((spu2.read16(spu2reg::kStatus) & spu2reg::kStatusDmaReady) != 0u, "STATX ready bit");
        t.IsFalse(spu2.takeDmaInterrupt(0u), "the caller times this interrupt");
        t.IsTrue(spu2.activity().line().find("dma_in=64 dma_out=0 dma_n=1@02800") != std::string::npos,
                 "the activity line has the transfer and where it went");

        std::vector<uint8_t> back(4096u);
        spu2test::writeAddress(spu2, 0u, spu2reg::kTransferAddress, 0x2800u);
        t.IsTrue(spu2.startDma(0u, back, 0x40u, 64u, false) == IopSpu2::DmaOutcome::Completed, "read back");
        t.Equals(std::memcmp(back.data() + 0x40u, iopRam.data() + 0x100u, 64u), 0, "sound RAM in IOP RAM");
        t.IsTrue(spu2.startDma(0u, iopRam, 4090u, 64u, true) == IopSpu2::DmaOutcome::Ignored, "past the end of IOP RAM");
    });

    tc.Run("AutoDMA: 1024 bytes play as 256 frames and the interrupt asks for more", [](TestCase &t)
    {
        IopSpu2 spu2;
        std::vector<int16_t> pcm(2u * 512u);
        for (uint32_t i = 0u; i < 256u; ++i)
        {
            pcm[i] = 1000;
            pcm[256u + i] = -2000;
            pcm[512u + i] = 3000;
            pcm[768u + i] = 4000;
        }
        std::vector<uint8_t> iopRam(8192u);
        std::memcpy(iopRam.data() + 0x200u, pcm.data(), pcm.size() * 2u);
        const uint32_t core1 = spu2reg::kCoreVolumeStride;
        spu2.write16(0x400u + spu2reg::kAutoDmaControl, 2u);
        spu2.write16(0x400u + spu2reg::kMixerEnable, 0x00C0u);
        spu2.write16(spu2reg::kInputVolume + core1, 0x7FFFu);
        spu2.write16(spu2reg::kInputVolume + core1 + 2u, 0x7FFFu);
        spu2.write16(spu2reg::kMasterVolume + core1, 0x3FFFu);
        spu2.write16(spu2reg::kMasterVolume + core1 + 2u, 0x3FFFu);

        t.IsTrue(spu2.startDma(1u, iopRam, 0x200u, 2048u, true) == IopSpu2::DmaOutcome::Streaming, "stream started");
        std::vector<int16_t> frames(300u * 2u);
        spu2.advance(256u, frames.data());
        t.IsTrue(near(frames[2u * 100u], 1000, 3) && near(frames[2u * 100u + 1u], -2000, 3), "first chunk, L then R");
        t.Equals(spu2.streamCursor(1u).value_or(0u), 0x200u + 1024u, "MADR after one chunk");
        t.IsFalse(spu2.takeDmaInterrupt(1u), "data still waiting");

        spu2.advance(1u, frames.data());
        t.IsTrue(near(frames[0], 3000, 3) && near(frames[1], 4000, 3), "second chunk");
        t.IsTrue(spu2.takeDmaInterrupt(1u), "last chunk taken: interrupt");
        t.IsFalse(spu2.takeDmaInterrupt(1u), "raised once");
        t.Equals(spu2.streamCursor(1u).value_or(0u), 0x200u + 2048u, "MADR at the end");
        t.Equals(spu2.activity().streamChunks, static_cast<uint64_t>(2u), "two chunks counted");
        t.Equals(spu2.activity().dmaInterrupts, static_cast<uint64_t>(1u), "one interrupt counted");

        spu2.advance(300u, frames.data());
        t.Equals(static_cast<int>(frames[2u * 299u]), 0, "silence when nothing restarts it");
        t.IsFalse(spu2.busy(), "stream drained");
    });
}
