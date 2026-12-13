#pragma once

#include <cstdint>

namespace ps2x::iop::detail
{
    // PS-ADPCM as the SPU2 plays it: 16-byte blocks, 28 samples each.
    inline constexpr uint32_t kAdpcmBlockBytes = 16u;
    inline constexpr uint32_t kAdpcmBlockWords = 8u;
    inline constexpr uint32_t kAdpcmSamplesPerBlock = 28u;
    inline constexpr uint8_t kAdpcmLoopEnd = 0x01u;
    inline constexpr uint8_t kAdpcmLoopRepeat = 0x02u;
    inline constexpr uint8_t kAdpcmLoopStart = 0x04u;

    // The two previous samples, which the predictor carries across blocks.
    struct AdpcmHistory
    {
        int32_t previous = 0;
        int32_t beforePrevious = 0;
    };

    // Flags byte of a block (kAdpcmLoopEnd | kAdpcmLoopRepeat | kAdpcmLoopStart).
    inline uint8_t adpcmBlockFlags(const uint8_t *block) { return block[1]; }

    // Decodes one block into 28 samples and leaves `history` ready for the
    // next one. Example: decodeAdpcmBlock(ramBytes + address * 2, history, out).
    void decodeAdpcmBlock(const uint8_t *block, AdpcmHistory &history, int16_t *samples);
}
