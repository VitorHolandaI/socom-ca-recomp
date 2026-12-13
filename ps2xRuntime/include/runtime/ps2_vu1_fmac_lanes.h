#pragma once

#include <cstdint>
#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h>
#endif

// Four-lane pieces of the VU1 FMAC path, shared by the flag classifier and by
// the code tools/vu1_aot/generate.py --fmac-lanes emits. Lane masks have x in
// bit 0 (SSE order); DEST and MAC have x in bit 3.
namespace vu1lanes
{
    // Lane-wise VU1Interpreter::normalizeOperand.
    inline __m128 normalizeOperands(__m128 value)
    {
        const __m128i bits = _mm_castps_si128(value);
        const __m128i exponentMask = _mm_set1_epi32(0x7F800000);
        const __m128i exponent = _mm_and_si128(bits, exponentMask);
        const __m128i sign = _mm_and_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        const __m128i denormal = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
        const __m128i huge = _mm_cmpeq_epi32(exponent, exponentMask);
        const __m128i saturated = _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF));
        __m128i out = _mm_andnot_si128(_mm_or_si128(denormal, huge), bits);
        out = _mm_or_si128(out, _mm_and_si128(denormal, sign));
        out = _mm_or_si128(out, _mm_and_si128(huge, saturated));
        return _mm_castsi128_ps(out);
    }

    inline __m128 loadNormalized(const float *lanes)
    {
        return normalizeOperands(_mm_loadu_ps(lanes));
    }

    inline __m128 splatNormalized(float value)
    {
        return normalizeOperands(_mm_set1_ps(value));
    }

    inline __m128i magnitudeBits(__m128 value)
    {
        return _mm_and_si128(_mm_castps_si128(value), _mm_set1_epi32(0x7FFFFFFF));
    }

    inline uint32_t laneBits(__m128i mask)
    {
        return static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(mask)));
    }

    // ADD/SUB/MUL under SKIP_UNREAD_FLAGS: lanes sitting exactly on FLT_MIN or
    // FLT_MAX, the only ones resolveFmacFlags sends to the exact path.
    inline uint32_t singleOpLimitLanes(__m128 result)
    {
        const __m128i magnitude = magnitudeBits(result);
        return laneBits(_mm_or_si128(_mm_cmpeq_epi32(magnitude, _mm_set1_epi32(0x00800000)),
                                     _mm_cmpeq_epi32(magnitude, _mm_set1_epi32(0x7F7FFFFF))));
    }

    // Lane-wise fmacSumKeepsRange (ps2_vu1_core.cpp): the MADD/MSUB result is
    // already the exact one. `acc` is the accumulator before normalization.
    inline uint32_t sumKeepsRangeLanes(__m128 result, __m128 acc)
    {
        const __m128i resultMag = magnitudeBits(result);
        const __m128i accMag = magnitudeBits(acc);
        // Magnitudes are below 2^31, so the signed compares are safe.
        const __m128i inRange = _mm_and_si128(_mm_cmpgt_epi32(resultMag, _mm_set1_epi32(0x01FFFFFF)),
                                              _mm_cmpgt_epi32(_mm_set1_epi32(0x7F000000), resultMag));
        const __m128i accFits = _mm_cmpgt_epi32(_mm_set1_epi32(0x7E000000), accMag);
        // Exponent fields compared after the shift: the sum cannot wrap there.
        const __m128i reach = _mm_add_epi32(_mm_srli_epi32(resultMag, 23), _mm_set1_epi32(21));
        const __m128i noCancel = _mm_cmpgt_epi32(reach, _mm_srli_epi32(accMag, 23));
        return laneBits(_mm_and_si128(_mm_and_si128(inRange, accFits), noCancel));
    }

    // ADD, SUB and MUL round once, so a float result strictly inside the normal
    // range proves the exact one is too. `negative` gets the sign lanes.
    inline bool singleResultIsNormal(__m128 result, uint32_t lanes, uint32_t &negative)
    {
        const __m128i magnitude = magnitudeBits(result);
        const __m128i normal = _mm_and_si128(_mm_cmpgt_epi32(magnitude, _mm_set1_epi32(0x00800000)),
                                             _mm_cmpgt_epi32(_mm_set1_epi32(0x7F7FFFFF), magnitude));
        negative = static_cast<uint32_t>(_mm_movemask_ps(result)) & lanes;
        return (laneBits(normal) & lanes) == lanes;
    }

    // MAC and DEST order their lanes the other way round: x is bit 3.
    inline uint32_t reverseLanes(uint32_t mask)
    {
        constexpr uint8_t reversed[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
        return reversed[mask & 0xFu];
    }

    // MAC word of an all-normal result: only the sign nibble can be set.
    inline uint32_t macSignBits(uint32_t negativeLanes)
    {
        return reverseLanes(negativeLanes) << 4;
    }

    // Writes the lanes of `mask` (x is bit 0) and keeps the others.
    inline void storeLanes(float *target, __m128 value, uint32_t mask)
    {
        if (mask == 0xFu)
        {
            _mm_storeu_ps(target, value);
            return;
        }
        const __m128i select = _mm_setr_epi32((mask & 1u) ? -1 : 0, (mask & 2u) ? -1 : 0,
                                              (mask & 4u) ? -1 : 0, (mask & 8u) ? -1 : 0);
        const __m128 keep = _mm_andnot_ps(_mm_castsi128_ps(select), _mm_loadu_ps(target));
        _mm_storeu_ps(target, _mm_or_ps(_mm_and_ps(_mm_castsi128_ps(select), value), keep));
    }
}
