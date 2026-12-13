#pragma once

#include "MiniTest.h"
#include "emulator/core/iop_spu2.h"

#include <array>
#include <cstdint>
#include <span>

// Shared by ps2_spu2_tests.cpp and ps2_spu2_voice_tests.cpp.
namespace spu2test
{
    using ps2x::iop::detail::IopSpu2;

    // Fastest attack, slowest decay, sustain level at the top.
    inline constexpr uint16_t kFastAdsr1 = 0x00FFu;
    // Sustain that neither rises nor falls for the length of a test.
    inline constexpr uint16_t kHoldAdsr2 = 0x1FC0u;
    inline constexpr uint32_t kSampleAddress = 0x4000u;

    // One 16-byte block: `shiftFilter` header, flags and 14 equal data bytes.
    inline std::array<uint8_t, 16> adpcmBlock(uint8_t shiftFilter, uint8_t flags, uint8_t data)
    {
        std::array<uint8_t, 16> block{};
        block.fill(data);
        block[0] = shiftFilter;
        block[1] = flags;
        return block;
    }

    inline void writeAddress(IopSpu2 &spu2, uint32_t core, uint32_t offset, uint32_t address)
    {
        spu2.write16(core * 0x400u + offset, static_cast<uint16_t>(address >> 16u));
        spu2.write16(core * 0x400u + offset + 2u, static_cast<uint16_t>(address));
    }

    inline uint32_t readAddress(const IopSpu2 &spu2, uint32_t core, uint32_t offset)
    {
        return (static_cast<uint32_t>(spu2.read16(core * 0x400u + offset)) << 16u) |
               spu2.read16(core * 0x400u + offset + 2u);
    }

    // Puts bytes in sound RAM through the data port of core 0.
    inline void upload(IopSpu2 &spu2, uint32_t wordAddress, std::span<const uint8_t> bytes)
    {
        writeAddress(spu2, 0u, ps2x::iop::detail::spu2reg::kTransferAddress, wordAddress);
        for (size_t i = 0u; i + 1u < bytes.size(); i += 2u)
            spu2.write16(ps2x::iop::detail::spu2reg::kTransferData,
                         static_cast<uint16_t>(bytes[i] | (bytes[i + 1u] << 8u)));
    }

    void voiceTests(TestCase &tc);
    void transferTests(TestCase &tc);
    void memoryTests(TestCase &tc);
    void clockTests(TestCase &tc);
}
