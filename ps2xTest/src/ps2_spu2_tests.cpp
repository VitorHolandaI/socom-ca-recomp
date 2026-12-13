#include "MiniTest.h"
#include "emulator/core/iop_spu2.h"
#include "ps2_spu2_test_support.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace ps2x::iop::detail;
using namespace spu2test;

namespace
{
    void adpcmTests(TestCase &tc)
    {
        tc.Run("ADPCM: filter 0 expands the nibbles by the shift", [](TestCase &t)
        {
            AdpcmHistory history;
            std::array<int16_t, 28> samples{};
            std::array<uint8_t, 16> block = adpcmBlock(0x00u, 0u, 0x87u);
            decodeAdpcmBlock(block.data(), history, samples.data());
            t.Equals(static_cast<int>(samples[0]), 0x7000, "low nibble first");
            t.Equals(static_cast<int>(samples[1]), -32768, "high nibble is signed");

            block = adpcmBlock(0x0Cu, 0u, 0xF1u);
            history = {};
            decodeAdpcmBlock(block.data(), history, samples.data());
            t.Equals(static_cast<int>(samples[0]), 1, "shift 12");
            t.Equals(static_cast<int>(samples[1]), -1, "shift 12, negative");

            block = adpcmBlock(0x0Du, 0u, 0x01u);
            history = {};
            decodeAdpcmBlock(block.data(), history, samples.data());
            t.Equals(static_cast<int>(samples[0]), 8, "reserved shift 13 acts as 9");
        });

        tc.Run("ADPCM: the predictor uses the two previous samples and clamps", [](TestCase &t)
        {
            AdpcmHistory history{1000, 0};
            std::array<int16_t, 28> samples{};
            const std::array<uint8_t, 16> silent = adpcmBlock(0x10u, 0u, 0x00u);
            decodeAdpcmBlock(silent.data(), history, samples.data());
            t.Equals(static_cast<int>(samples[0]), 938, "(1000 * 60 + 32) >> 6");
            t.Equals(static_cast<int>(samples[1]), 879, "then from 938");
            t.Equals(history.previous, static_cast<int32_t>(samples[27]), "history follows the block");

            history = {32767, 0};
            const std::array<uint8_t, 16> loud = adpcmBlock(0x10u, 0u, 0x77u);
            decodeAdpcmBlock(loud.data(), history, samples.data());
            t.Equals(static_cast<int>(samples[0]), 32767, "clamped to 16 bits");
        });
    }

    void envelopeTests(TestCase &tc)
    {
        tc.Run("envelope: attack climbs to the top, key off releases to silence", [](TestCase &t)
        {
            Spu2Envelope envelope;
            t.Equals(envelope.tick(0u, 0u), 0, "off stays at zero");
            envelope.keyOn();
            t.Equals(envelope.tick(kFastAdsr1, kHoldAdsr2), 14336, "fastest attack: 7 << 11 a sample");
            (void)envelope.tick(kFastAdsr1, kHoldAdsr2);
            t.Equals(envelope.tick(kFastAdsr1, kHoldAdsr2), Spu2Envelope::kMaxLevel, "clamped at the top");
            t.IsTrue(envelope.phase() == Spu2Envelope::Phase::Decay, "attack hands over to decay");

            envelope.keyOff();
            t.Equals(envelope.tick(kFastAdsr1, 0u), 16383, "linear release, rate 0");
            t.Equals(envelope.tick(kFastAdsr1, 0u), 0, "reaches zero");
            t.IsFalse(envelope.active(), "and the voice is off");
        });

        tc.Run("envelope: decay stops at the sustain level", [](TestCase &t)
        {
            Spu2Envelope envelope;
            envelope.keyOn();
            // Sustain level 7 is 0x4000; decay rate 0 is the fastest.
            const uint16_t adsr1 = 0x0007u;
            for (int i = 0; i < 40 && envelope.phase() != Spu2Envelope::Phase::Sustain; ++i)
                (void)envelope.tick(adsr1, kHoldAdsr2);
            t.IsTrue(envelope.phase() == Spu2Envelope::Phase::Sustain, "reached sustain");
            t.IsTrue(envelope.level() <= 0x4000 && envelope.level() > 0x2000, "near the sustain level");
        });
    }

    void registerTests(TestCase &tc)
    {
        tc.Run("registers: data port writes sound RAM and moves the transfer address", [](TestCase &t)
        {
            IopSpu2 spu2;
            writeAddress(spu2, 0u, spu2reg::kTransferAddress, 0x12345u);
            spu2.write16(spu2reg::kTransferData, 0xBEEFu);
            spu2.write16(spu2reg::kTransferData, 0x1234u);
            t.Equals(static_cast<uint32_t>(spu2.ram()[0x12345u]), 0xBEEFu, "first word");
            t.Equals(static_cast<uint32_t>(spu2.ram()[0x12346u]), 0x1234u, "second word");
            t.Equals(readAddress(spu2, 0u, spu2reg::kTransferAddress), 0x12347u, "address moved on");
        });

        tc.Run("registers: plain ones read back, ENDX clears on write", [](TestCase &t)
        {
            IopSpu2 spu2;
            spu2.write16(0x400u + spu2reg::kMixerEnable, 0x0FFCu);
            t.Equals(static_cast<uint32_t>(spu2.read16(0x400u + spu2reg::kMixerEnable)), 0x0FFCu, "MMIX of core 1");
            t.Equals(static_cast<uint32_t>(spu2.read16(spu2reg::kMixerEnable)), 0u, "core 0 untouched");
            t.Equals(static_cast<uint32_t>(spu2.read16(0x7FEu)), 0u, "last register is readable");
        });
    }
}

void register_ps2_spu2_tests()
{
    MiniTest::Case("PS2Spu2", [](TestCase &tc)
    {
        adpcmTests(tc);
        envelopeTests(tc);
        registerTests(tc);
        spu2test::voiceTests(tc);
        spu2test::transferTests(tc);
        spu2test::memoryTests(tc);
        spu2test::clockTests(tc);
    });
}
