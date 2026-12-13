#include "runtime/ps2_vu0_native.h"

#include "runtime/ps2_vu1_fmac_lanes.h"
#include "runtime/ps2_vu1_simd_flags.h"

#include <cstring>

namespace vu0native
{
    namespace
    {
        // Upper words of the four instructions, for the exact flag classifier.
        constexpr uint32_t kMulaX = 0x01C821BCu;
        constexpr uint32_t kMaddaY = 0x01C828BDu;
        constexpr uint32_t kMaddaZ = 0x01C830BEu;
        constexpr uint32_t kMaddW = 0x01C03A4Bu;
        constexpr uint8_t kDestXyz = 0xEu;

        // The VU rounds toward zero; MXCSR is much cheaper than fesetround.
        class VuRounding
        {
        public:
            VuRounding() : m_saved(_mm_getcsr()) { _mm_setcsr((m_saved & ~0x6000u) | 0x6000u); }
            ~VuRounding() { _mm_setcsr(m_saved); }

        private:
            uint32_t m_saved;
        };

        // One FMAC: classify, commit MAC and STATUS, store x, y and z.
        bool commitFmac(VU1State &state, uint32_t upper, __m128 value, float *destination)
        {
            float result[4];
            _mm_storeu_ps(result, value);
            vu1flags::FmacFlagWords words;
            if (!vu1flags::classifyFmacSimd(state, upper, kDestXyz, result, words))
                return false;
            const uint32_t current = words.status & 0xFu;
            state.mac = words.mac;
            state.status = (state.status & 0xFF0u) | current | ((current | words.sticky) << 6);
            std::memcpy(destination, result, 3u * sizeof(float));
            return true;
        }

        __m128 product(const float *column, float scalar)
        {
            return _mm_mul_ps(vu1lanes::loadNormalized(column), vu1lanes::splatNormalized(scalar));
        }

        __m128 sum(const VU1State &state, __m128 term)
        {
            return _mm_add_ps(vu1lanes::normalizeOperands(_mm_loadu_ps(state.acc)), term);
        }
    }

    bool transformPoint(VU1State &state)
    {
        const VuRounding rounding;
        const VU1State saved = state;
        const float *point = state.vf[8];
        const bool done =
            commitFmac(state, kMulaX, product(state.vf[4], point[0]), state.acc) &&
            commitFmac(state, kMaddaY, sum(state, product(state.vf[5], point[1])), state.acc) &&
            commitFmac(state, kMaddaZ, sum(state, product(state.vf[6], point[2])), state.acc) &&
            commitFmac(state, kMaddW, sum(state, product(state.vf[7], state.vf[0][3])), state.vf[9]);
        if (!done)
        {
            state = saved;
            return false;
        }
        state.pc = kTransformPointExitPc;
        return true;
    }
}
