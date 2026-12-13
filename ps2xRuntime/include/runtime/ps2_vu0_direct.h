#pragma once

#include "runtime/ps2_vu1_fmac_lanes.h"

#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdint>

struct R5900Context;

// Pieces of the plain C++ VU0 routines tools/vu1_aot/direct_vu0.py generates.
// Lane masks have x in bit 0 (SSE order).
namespace vu0direct
{
    // The VU rounds toward zero; MXCSR is much cheaper than fesetround.
    class VuRounding
    {
    public:
        VuRounding() : m_saved(_mm_getcsr()) { _mm_setcsr((m_saved & ~0x6000u) | 0x6000u); }
        ~VuRounding() { _mm_setcsr(m_saved); }
        VuRounding(const VuRounding &) = delete;
        VuRounding &operator=(const VuRounding &) = delete;

    private:
        uint32_t m_saved;
    };

    inline __m128 in(__m128 value) { return vu1lanes::normalizeOperands(value); }
    inline __m128 vfZero() { return _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f); }

    template <int Lane>
    inline __m128 lane(__m128 value)
    {
        return in(_mm_shuffle_ps(value, value, _MM_SHUFFLE(Lane, Lane, Lane, Lane)));
    }

    // Outer product operands: x takes y (yzx) or z (zxy), w becomes zero.
    inline __m128 yzx(__m128 value)
    {
        const __m128 xyz = _mm_shuffle_ps(value, value, _MM_SHUFFLE(3, 0, 2, 1));
        return _mm_and_ps(xyz, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
    }

    inline __m128 zxy(__m128 value)
    {
        const __m128 xyz = _mm_shuffle_ps(value, value, _MM_SHUFFLE(3, 1, 0, 2));
        return _mm_and_ps(xyz, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
    }

    // `written` in the lanes of Mask, `old` elsewhere.
    template <uint32_t Mask>
    inline __m128 keep(__m128 old, __m128 written)
    {
        const __m128 select = _mm_castsi128_ps(_mm_set_epi32(
            (Mask & 8u) ? -1 : 0, (Mask & 4u) ? -1 : 0, (Mask & 2u) ? -1 : 0, (Mask & 1u) ? -1 : 0));
        return _mm_or_ps(_mm_and_ps(select, written), _mm_andnot_ps(select, old));
    }

    // False when the exact interpreter could store another value for a sum.
    inline bool safeSum(__m128 result, __m128 accumulator, uint32_t lanes)
    {
        const __m128i zero = _mm_cmpeq_epi32(vu1lanes::magnitudeBits(result), _mm_setzero_si128());
        const __m128i accSmall = _mm_cmpgt_epi32(_mm_set1_epi32(0x7E000000),
                                                 vu1lanes::magnitudeBits(accumulator));
        const uint32_t exactZero = vu1lanes::laneBits(_mm_and_si128(zero, accSmall));
        return ((vu1lanes::sumKeepsRangeLanes(result, accumulator) | exactZero) & lanes) == lanes;
    }

    // The EE registers a routine works on; exitPc is set when it returns true.
    struct Regs
    {
        __m128 *vf;
        __m128 &acc;
        uint16_t *vi;
        float &q;
        float &i;
        uint32_t exitPc;
    };

    inline float firstLane(__m128 value) { return _mm_cvtss_f32(value); }
    inline __m128 splat(float value) { return in(_mm_set1_ps(value)); }

    inline float immediate(uint32_t word) { return firstLane(splat(std::bit_cast<float>(word))); }

    inline int16_t laneLow16(__m128 value, int laneIndex)
    {
        alignas(16) uint32_t words[4];
        _mm_store_si128(reinterpret_cast<__m128i *>(words), _mm_castps_si128(value));
        return static_cast<int16_t>(words[laneIndex] & 0xFFFFu);
    }

    // DIV: a zero divisor saturates with the sign of both operands.
    inline float divide(__m128 numerator, __m128 divisor)
    {
        const float top = firstLane(numerator);
        const float bottom = firstLane(divisor);
        if (bottom == 0.0f)
            return std::signbit(top) != std::signbit(bottom) ? -FLT_MAX : FLT_MAX;
        return firstLane(splat(top / bottom));
    }

    inline __m128 ftoi4(__m128 value)
    {
        alignas(16) float lanes[4];
        alignas(16) int32_t fixed[4];
        _mm_store_ps(lanes, in(value));
        for (int index = 0; index < 4; ++index)
        {
            const double scaled = static_cast<double>(lanes[index]) * 16.0;
            fixed[index] = static_cast<int32_t>(std::fmin(std::fmax(scaled, -2147483648.0), 2147483647.0));
        }
        return _mm_castsi128_ps(_mm_load_si128(reinterpret_cast<const __m128i *>(fixed)));
    }

    enum class Exact
    {
        Add,
        Sub,
        Mul,
        Madd,
    };

    // MAC flags (Z and S) of one FMAC, from the exact result. False on a lane
    // that would overflow or underflow: the interpreter handles those.
    template <Exact Kind, uint32_t Lanes>
    inline bool exactMac(uint32_t &mac, __m128 left, __m128 right, __m128 accumulator)
    {
        alignas(16) float a[4];
        alignas(16) float b[4];
        alignas(16) float c[4];
        _mm_store_ps(a, left);
        _mm_store_ps(b, right);
        _mm_store_ps(c, accumulator);
        mac = 0u;
        for (uint32_t index = 0; index < 4u; ++index)
        {
            if ((Lanes & (1u << index)) == 0u)
                continue;
            const double x = a[index];
            const double y = b[index];
            double exact = 0.0;
            if constexpr (Kind == Exact::Add)
                exact = x + y;
            else if constexpr (Kind == Exact::Sub)
                exact = x - y;
            else if constexpr (Kind == Exact::Mul)
                exact = x * y;
            else
                exact = static_cast<double>(c[index]) + x * y;
            const double magnitude = std::fabs(exact);
            if (magnitude != 0.0 && (magnitude <= FLT_MIN || magnitude >= FLT_MAX))
                return false;
            // MAC puts x in the high bit of each nibble.
            if (magnitude == 0.0)
                mac |= 1u << (3u - index);
            if (std::signbit(exact))
                mac |= 1u << (7u - index);
        }
        return true;
    }

    // Runs the routine on the EE registers. False leaves ctx untouched.
    // Example: if (runOnContext(ctx, hash, 0x60u)) return;
    bool runOnContext(R5900Context *ctx, uint64_t codeHash, uint32_t startPC);

    // PS2X_VU0_DIRECT_CHECK: reruns from `input` and compares with the
    // interpreter's context. MAC and STATUS are left out, the game never
    // reads the ones a microprogram leaves.
    void checkAgainst(const R5900Context &input, const R5900Context &interpreted,
                      uint64_t codeHash, uint32_t startPC);
}

// Defined by the generated VU0 code; false for a routine it did not convert.
bool vu0RunDirect(uint64_t codeHash, uint32_t startPC, vu0direct::Regs &regs);
