#pragma once

#include "runtime/ps2_vu1.h"
#include "runtime/ps2_vu1_fmac_lanes.h"

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

// The VU arithmetic the native vertex commands share. Every FMAC normalizes
// operands and result; the thread already rounds toward zero and each command
// turns FlushingDenormals on, so most of that comes from the CPU.
namespace vu1native::math
{
    constexpr uint32_t kQwordBytes = 16u;
    // Lane masks with x in bit 0.
    constexpr uint32_t kX = 1u, kY = 2u, kZ = 4u, kW = 8u;
    constexpr uint32_t kXY = kX | kY, kXYZ = kX | kY | kZ, kXYZW = 0xFu;

    inline uint8_t *qword(uint8_t *vuData, uint32_t dataSize, int32_t address)
    {
        return vuData + ((static_cast<uint32_t>(address) * kQwordBytes) & (dataSize - 1u));
    }

    inline void load(float *target, const uint8_t *source, uint32_t lanes)
    {
        vu1lanes::storeLanes(target, _mm_loadu_ps(reinterpret_cast<const float *>(source)), lanes);
    }

    // ILW: the low half of one word, sign extended.
    inline int32_t loadInteger(const uint8_t *source, uint32_t lane)
    {
        uint32_t word = 0u;
        std::memcpy(&word, source + lane * 4u, sizeof(word));
        return static_cast<int16_t>(word & 0xFFFFu);
    }

    // ISW: the register zero extended into one word.
    inline void storeInteger(uint8_t *target, uint32_t lane, int32_t value)
    {
        const uint32_t word = static_cast<uint16_t>(value);
        std::memcpy(target + lane * 4u, &word, sizeof(word));
    }

    // Flush to zero and denormals are zero, for the life of one command: with
    // round toward zero this leaves only infinity and NaN to fix, on inputs.
    class FlushingDenormals
    {
    public:
        FlushingDenormals() : m_saved(_mm_getcsr()) { _mm_setcsr(m_saved | 0x8040u); }
        ~FlushingDenormals() { _mm_setcsr(m_saved); }
        FlushingDenormals(const FlushingDenormals &) = delete;
        FlushingDenormals &operator=(const FlushingDenormals &) = delete;

    private:
        uint32_t m_saved;
    };

    // Exponent 255 is an ordinary huge number to the VU: keep the sign, FLT_MAX.
    inline __m128 clampHuge(__m128 value)
    {
        const __m128i bits = _mm_castps_si128(value);
        const __m128i exponent = _mm_set1_epi32(0x7F800000);
        const __m128i huge = _mm_cmpeq_epi32(_mm_and_si128(bits, exponent), exponent);
        // exponent 254 with a full mantissa: clear bit 23, set the mantissa.
        const __m128i kept = _mm_andnot_si128(_mm_and_si128(huge, _mm_set1_epi32(0x00800000)), bits);
        return _mm_castsi128_ps(_mm_or_si128(kept, _mm_and_si128(huge, _mm_set1_epi32(0x007FFFFF))));
    }

    inline __m128 loadOperand(const float *lanes)
    {
        return clampHuge(_mm_loadu_ps(lanes));
    }

    // product, sum and accumulate need FlushingDenormals in scope; `t` must
    // already be free of infinity and NaN.
    inline __m128 product(const float *s, __m128 t)
    {
        return _mm_mul_ps(loadOperand(s), t);
    }

    inline __m128 sum(const float *s, __m128 t)
    {
        return _mm_add_ps(loadOperand(s), t);
    }

    // The guest judges zero, underflow and overflow on the exact sum, not on
    // the twice rounded float; only those three replace the rounded value.
    inline __m128 patchSpecialSums(__m128 rounded, __m128 acc, __m128 s, __m128 t)
    {
        float out[4], a[4], b[4], c[4];
        _mm_storeu_ps(out, rounded);
        _mm_storeu_ps(a, acc);
        _mm_storeu_ps(b, s);
        _mm_storeu_ps(c, t);
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            const double exact = static_cast<double>(a[lane]) +
                                 static_cast<double>(b[lane]) * static_cast<double>(c[lane]);
            const double magnitude = std::fabs(exact);
            if (magnitude > static_cast<double>(FLT_MAX))
                out[lane] = std::signbit(exact) ? -FLT_MAX : FLT_MAX;
            else if (magnitude < static_cast<double>(FLT_MIN))
                out[lane] = std::signbit(exact) ? -0.0f : 0.0f;
        }
        return _mm_loadu_ps(out);
    }

    // Flush mode zeroes a denormal b * c before the add, and the guest still
    // adds it: redo that rare sum without the mode. Not inlined, so the
    // compiler cannot reuse the flushed product.
    __attribute__((noinline)) inline __m128 sumWithDenormalProduct(__m128 acc, __m128 s, __m128 t)
    {
        const uint32_t mode = _mm_getcsr();
        _mm_setcsr(mode & ~0x8040u);
        const __m128 result = _mm_add_ps(
            vu1lanes::normalizeOperands(acc),
            _mm_mul_ps(vu1lanes::normalizeOperands(s), vu1lanes::normalizeOperands(t)));
        const __m128 normal = vu1lanes::normalizeOperands(result);
        _mm_setcsr(mode);
        return normal;
    }

    // acc + b * c as the guest adds it; all three already normalized.
    inline __m128 addProduct(__m128 acc, __m128 b, __m128 c)
    {
        const __m128 scaled = _mm_mul_ps(b, c);
        // A zero product of two nonzero factors may be a flushed denormal.
        const __m128 zero = _mm_setzero_ps();
        const __m128 flushed = _mm_and_ps(_mm_cmpeq_ps(scaled, zero),
                                          _mm_and_ps(_mm_cmpneq_ps(b, zero), _mm_cmpneq_ps(c, zero)));
        if (_mm_movemask_ps(flushed) != 0)
            return sumWithDenormalProduct(acc, b, c);
        return _mm_add_ps(acc, scaled);
    }

    // MADD with a broadcast factor: acc + s * t.
    inline __m128 accumulate(const float *acc, const float *s, float t)
    {
        const __m128 rawAcc = _mm_loadu_ps(acc);
        const __m128 a = clampHuge(rawAcc);
        const __m128 b = loadOperand(s);
        const __m128 c = clampHuge(_mm_set1_ps(t));
        __m128 result = addProduct(a, b, c);
        if (vu1lanes::sumKeepsRangeLanes(result, rawAcc) != kXYZW)
            result = patchSpecialSums(result, a, b, c);
        return result;
    }

    // One normalized operand as the exact path of the guest sees it.
    inline double wide(float value)
    {
        return static_cast<double>(_mm_cvtss_f32(vu1lanes::splatNormalized(value)));
    }

    // MAC and the current Z/S/U/O bits of an FMAC, from its exact result.
    inline void setFlags(VU1State &state, const double (&exact)[4], uint32_t lanes)
    {
        uint32_t mac = 0u, status = 0u;
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            if ((lanes & (1u << lane)) == 0u)
                continue;
            const double magnitude = std::fabs(exact[lane]);
            const bool under = magnitude != 0.0 && magnitude < static_cast<double>(FLT_MIN);
            const bool over = magnitude > static_cast<double>(FLT_MAX);
            const uint32_t found = ((magnitude == 0.0 || under) ? 0x1u : 0u) |
                                   (std::signbit(exact[lane]) ? 0x2u : 0u) | (under ? 0x4u : 0u) |
                                   (over ? 0x8u : 0u);
            status |= found;
            const uint32_t bit = 3u - lane; // MAC puts x in the high bit of each nibble
            for (uint32_t kind = 0u; kind < 4u; ++kind)
                mac |= ((found >> kind) & 1u) << (kind * 4u + bit);
        }
        state.mac = mac;
        state.status = (state.status & ~0xFu) | status;
    }

    // FTOI: truncation with saturation of the normalized value.
    inline int32_t floatToInt(float value, float scale)
    {
        const float normal = _mm_cvtss_f32(vu1lanes::splatNormalized(value));
        const double scaled = static_cast<double>(normal) * static_cast<double>(scale);
        if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max()))
            return std::numeric_limits<int32_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min()))
            return std::numeric_limits<int32_t>::min();
        return static_cast<int32_t>(scaled);
    }

    inline void toFixed(float (&reg)[4], float scale)
    {
        for (float &lane : reg)
        {
            const int32_t fixed = floatToInt(lane, scale);
            std::memcpy(&lane, &fixed, sizeof(fixed));
        }
    }
}
