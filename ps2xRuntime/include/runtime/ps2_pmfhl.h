#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h>
#endif

// PMFHL reads both multiply pipelines (PCSX2 pcsx2/MMI.cpp, PMFHL): the upper
// half of the result comes from HI1/LO1. __muldi3 depends on it.
namespace ps2pmfhl
{
    inline __m128i pipelines(uint64_t first, uint64_t second)
    {
        return _mm_set_epi64x(static_cast<long long>(second), static_cast<long long>(first));
    }

    inline __m128i lw(uint64_t hi, uint64_t lo, uint64_t hi1, uint64_t lo1)
    {
        return _mm_set_epi32(static_cast<int>(hi1), static_cast<int>(lo1),
                             static_cast<int>(hi), static_cast<int>(lo));
    }

    inline __m128i uw(uint64_t hi, uint64_t lo, uint64_t hi1, uint64_t lo1)
    {
        return lw(hi >> 32, lo >> 32, hi1 >> 32, lo1 >> 32);
    }

    // HI:LO of one pipeline clamped to a signed word, sign-extended to 64 bits.
    inline int64_t saturatedWordPair(uint64_t hi, uint64_t lo)
    {
        const int64_t joined = static_cast<int64_t>((hi << 32) | (lo & 0xFFFFFFFFull));
        return std::clamp<int64_t>(joined, std::numeric_limits<int32_t>::min(),
                                   std::numeric_limits<int32_t>::max());
    }

    inline __m128i slw(uint64_t hi, uint64_t lo, uint64_t hi1, uint64_t lo1)
    {
        return _mm_set_epi64x(saturatedWordPair(hi1, lo1), saturatedWordPair(hi, lo));
    }

    // Halfword packing yields LO LO1 HI HI1; the hardware order is LO HI LO1 HI1.
    inline __m128i interleavePairs(__m128i packed)
    {
        return _mm_shuffle_epi32(packed, _MM_SHUFFLE(3, 1, 2, 0));
    }

    inline __m128i lh(uint64_t hi, uint64_t lo, uint64_t hi1, uint64_t lo1)
    {
        const __m128i lowHalf = _mm_set1_epi32(0xFFFF);
        return interleavePairs(_mm_packus_epi32(_mm_and_si128(pipelines(lo, lo1), lowHalf),
                                                _mm_and_si128(pipelines(hi, hi1), lowHalf)));
    }

    inline __m128i sh(uint64_t hi, uint64_t lo, uint64_t hi1, uint64_t lo1)
    {
        return interleavePairs(_mm_packs_epi32(pipelines(lo, lo1), pipelines(hi, hi1)));
    }
}

namespace ps2pmfhl
{
    // The two 64-bit halves of the 128-bit HI and LO registers.
    struct ParallelAccumulators
    {
        uint64_t &hi;
        uint64_t &lo;
        uint64_t &hi1;
        uint64_t &lo1;
    };

    // Writes the lanes to HI/LO and returns rd = LO.w0, HI.w0, LO.w2, HI.w2.
    inline __m128i storeLanes(__m128i loLanes, __m128i hiLanes, ParallelAccumulators acc)
    {
        acc.lo = static_cast<uint64_t>(_mm_cvtsi128_si64(loLanes));
        acc.lo1 = static_cast<uint64_t>(_mm_extract_epi64(loLanes, 1));
        acc.hi = static_cast<uint64_t>(_mm_cvtsi128_si64(hiLanes));
        acc.hi1 = static_cast<uint64_t>(_mm_extract_epi64(hiLanes, 1));
        return lw(acc.hi, acc.lo, acc.hi1, acc.lo1);
    }

    // Eight signed 16x16 products: p0..p3 and p4..p7 (PCSX2 MMI.cpp, PMULTH).
    struct HalfwordProducts
    {
        __m128i lower;
        __m128i upper;
        // LO takes p0 p1 p4 p5 and HI takes p2 p3 p6 p7.
        [[nodiscard]] __m128i forLo() const { return _mm_unpacklo_epi64(lower, upper); }
        [[nodiscard]] __m128i forHi() const { return _mm_unpackhi_epi64(lower, upper); }
    };

    inline HalfwordProducts halfwordProducts(__m128i rs, __m128i rt)
    {
        const __m128i low = _mm_mullo_epi16(rs, rt);
        const __m128i high = _mm_mulhi_epi16(rs, rt);
        return {_mm_unpacklo_epi16(low, high), _mm_unpackhi_epi16(low, high)};
    }

    inline __m128i pmulth(__m128i rs, __m128i rt, ParallelAccumulators acc)
    {
        const HalfwordProducts products = halfwordProducts(rs, rt);
        return storeLanes(products.forLo(), products.forHi(), acc);
    }

    // rd = the four pair sums; the odd products stay in lanes 1 and 3.
    inline __m128i phmadh(__m128i rs, __m128i rt, ParallelAccumulators acc)
    {
        const HalfwordProducts products = halfwordProducts(rs, rt);
        const __m128i sums = _mm_madd_epi16(rs, rt);
        return storeLanes(_mm_blend_epi16(sums, products.forLo(), 0xCC),
                          _mm_blend_epi16(_mm_srli_si128(sums, 4), products.forHi(), 0xCC), acc);
    }
}

#define PS2_PARALLEL_ACC(ctx) \
    ps2pmfhl::ParallelAccumulators{(ctx)->hi, (ctx)->lo, (ctx)->hi1, (ctx)->lo1}
#define PS2_PMULTH(ctx, rd, rs, rt) \
    SET_GPR_VEC(ctx, rd, ps2pmfhl::pmulth(GPR_VEC(ctx, rs), GPR_VEC(ctx, rt), PS2_PARALLEL_ACC(ctx)))
#define PS2_PHMADH(ctx, rd, rs, rt) \
    SET_GPR_VEC(ctx, rd, ps2pmfhl::phmadh(GPR_VEC(ctx, rs), GPR_VEC(ctx, rt), PS2_PARALLEL_ACC(ctx)))

// Generated code passes only ctx->hi and ctx->lo; pasting "1" reaches
// ctx->hi1 and ctx->lo1 without regenerating it.
#define PS2_PMFHL_LW(hi, lo) ps2pmfhl::lw((hi), (lo), (hi##1), (lo##1))
#define PS2_PMFHL_UW(hi, lo) ps2pmfhl::uw((hi), (lo), (hi##1), (lo##1))
#define PS2_PMFHL_SLW(hi, lo) ps2pmfhl::slw((hi), (lo), (hi##1), (lo##1))
#define PS2_PMFHL_LH(hi, lo) ps2pmfhl::lh((hi), (lo), (hi##1), (lo##1))
#define PS2_PMFHL_SH(hi, lo) ps2pmfhl::sh((hi), (lo), (hi##1), (lo##1))
