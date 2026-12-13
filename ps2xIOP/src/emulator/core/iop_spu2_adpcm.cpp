#include "iop_spu2_adpcm.h"

#include <algorithm>

namespace ps2x::iop::detail
{
    void decodeAdpcmBlock(const uint8_t *block, AdpcmHistory &history, int16_t *samples)
    {
        static constexpr int32_t kPredictor[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
        // Shifts 13 to 15 are reserved; the hardware behaves as if they were 9.
        const uint32_t rawShift = block[0] & 0x0Fu;
        const uint32_t shift = rawShift > 12u ? 9u : rawShift;
        const int32_t *predictor = kPredictor[std::min<uint32_t>(block[0] >> 4u, 4u)];
        for (uint32_t index = 0u; index < kAdpcmSamplesPerBlock; ++index)
        {
            const uint32_t nibble = (block[2u + index / 2u] >> ((index & 1u) * 4u)) & 0x0Fu;
            const int32_t delta = static_cast<int16_t>(nibble << 12u) >> shift;
            const int32_t predicted = (history.previous * predictor[0] + history.beforePrevious * predictor[1] + 32) >> 6;
            const int32_t sample = std::clamp(delta + predicted, -32768, 32767);
            samples[index] = static_cast<int16_t>(sample);
            history.beforePrevious = history.previous;
            history.previous = sample;
        }
    }
}
