#include "runtime/ps2_vu1_simd_flags.h"

#include "runtime/ps2_vu1_fmac_lanes.h"

#include <cfloat>
#include <cstring>

namespace
{
    using vu1lanes::normalizeOperands;
    using vu1lanes::reverseLanes;

    enum class FmacKind : uint8_t { Add, Sub, Mul, MulAdd, MulSub, OuterMul, OuterSub, Other };
    enum class FmacSource : uint8_t { Vector, Broadcast, Q, I };

    struct FmacForm
    {
        FmacKind kind = FmacKind::Other;
        FmacSource source = FmacSource::Vector;
        uint8_t broadcastLane = 0u;
    };

    // Same table for the plain and the ACC (special) encodings, except 0x2E.
    FmacForm decodeFmacForm(uint32_t upper)
    {
        using K = FmacKind;
        using S = FmacSource;
        const uint32_t op = upper & 0x3Fu;
        const bool special = op >= 0x3Cu;
        const uint32_t index = special ? ((upper & 3u) | ((upper >> 4) & 0x7Cu)) : op;
        const uint8_t lane = static_cast<uint8_t>(index & 3u);
        if (index <= 0x0Fu)
        {
            constexpr K kinds[4] = {K::Add, K::Sub, K::MulAdd, K::MulSub};
            return {kinds[index >> 2], S::Broadcast, lane};
        }
        if (index >= 0x18u && index <= 0x1Bu)
            return {K::Mul, S::Broadcast, lane};
        switch (index)
        {
        case 0x1C: return {K::Mul, S::Q};
        case 0x1E: return {K::Mul, S::I};
        case 0x20: return {K::Add, S::Q};
        case 0x21: return {K::MulAdd, S::Q};
        case 0x22: return {K::Add, S::I};
        case 0x23: return {K::MulAdd, S::I};
        case 0x24: return {K::Sub, S::Q};
        case 0x25: return {K::MulSub, S::Q};
        case 0x26: return {K::Sub, S::I};
        case 0x27: return {K::MulSub, S::I};
        case 0x28: return {K::Add};
        case 0x29: return {K::MulAdd};
        case 0x2A: return {K::Mul};
        case 0x2C: return {K::Sub};
        case 0x2D: return {K::MulSub};
        case 0x2E: return {special ? K::OuterMul : K::OuterSub};
        default: return {};
        }
    }

    __m128 sourceOperand(const VU1State &state, uint32_t upper, const FmacForm &form)
    {
        const float *vt = state.vf[(upper >> 16) & 0x1Fu];
        switch (form.source)
        {
        case FmacSource::Broadcast: return normalizeOperands(_mm_set1_ps(vt[form.broadcastLane]));
        case FmacSource::Q: return normalizeOperands(_mm_set1_ps(state.q));
        case FmacSource::I: return normalizeOperands(_mm_set1_ps(state.i));
        default: return normalizeOperands(_mm_loadu_ps(vt));
        }
    }

    // Four doubles: lanes x,y in `low` and z,w in `high`.
    struct WideLanes
    {
        __m128d low;
        __m128d high;
    };

    WideLanes widen(__m128 value)
    {
        return {_mm_cvtps_pd(value), _mm_cvtps_pd(_mm_movehl_ps(value, value))};
    }

    struct LaneClasses
    {
        uint32_t sign = 0u;
        uint32_t zero = 0u;
        uint32_t under = 0u;
        uint32_t over = 0u;
        uint32_t onLimit = 0u; // equal to FLT_MAX or FLT_MIN
    };

    // Bit c of every mask stands for component c (x is bit 0).
    LaneClasses classify(const WideLanes &lanes)
    {
        const __m128d absMask = _mm_castsi128_pd(_mm_set1_epi64x(0x7FFFFFFFFFFFFFFFll));
        const __m128d low = _mm_and_pd(lanes.low, absMask);
        const __m128d high = _mm_and_pd(lanes.high, absMask);
        const auto mask = [](__m128d a, __m128d b)
        { return static_cast<uint32_t>(_mm_movemask_pd(a) | (_mm_movemask_pd(b) << 2)); };
        const __m128d zero = _mm_setzero_pd();
        const __m128d maximum = _mm_set1_pd(static_cast<double>(FLT_MAX));
        const __m128d minimum = _mm_set1_pd(static_cast<double>(FLT_MIN));
        LaneClasses out;
        out.sign = mask(lanes.low, lanes.high);
        out.zero = mask(_mm_cmpeq_pd(low, zero), _mm_cmpeq_pd(high, zero));
        out.over = mask(_mm_cmpgt_pd(low, maximum), _mm_cmpgt_pd(high, maximum));
        out.under = mask(_mm_cmplt_pd(low, minimum), _mm_cmplt_pd(high, minimum)) & ~out.zero;
        out.onLimit = mask(_mm_cmpeq_pd(low, maximum), _mm_cmpeq_pd(high, maximum)) |
                      mask(_mm_cmpeq_pd(low, minimum), _mm_cmpeq_pd(high, minimum));
        return out;
    }

    uint32_t statusBits(const LaneClasses &c, uint32_t lanes)
    {
        return (((c.zero | c.under) & lanes) != 0u ? 0x1u : 0u) |
               ((c.sign & lanes) != 0u ? 0x2u : 0u) |
               ((c.under & lanes) != 0u ? 0x4u : 0u) |
               ((c.over & lanes) != 0u ? 0x8u : 0u);
    }

    // Zero, underflow and overflow replace the rounded float, like the PS2.
    void patchSpecialLanes(float result[4], const LaneClasses &c, uint32_t lanes)
    {
        for (uint32_t pending = (c.zero | c.under | c.over) & lanes; pending != 0u;
             pending &= pending - 1u)
        {
            const uint32_t component = static_cast<uint32_t>(__builtin_ctz(pending));
            uint32_t bits = ((c.sign >> component) & 1u) << 31;
            if ((c.over >> component) & 1u)
                bits |= 0x7F7FFFFFu;
            std::memcpy(&result[component], &bits, sizeof(bits));
        }
    }

    // Common case: every lane is a normal number, so only the sign can be set.
    bool allStrictlyNormal(const WideLanes &lanes, uint32_t dest)
    {
        const __m128d absMask = _mm_castsi128_pd(_mm_set1_epi64x(0x7FFFFFFFFFFFFFFFll));
        const __m128d maximum = _mm_set1_pd(static_cast<double>(FLT_MAX));
        const __m128d minimum = _mm_set1_pd(static_cast<double>(FLT_MIN));
        const auto inside = [&](__m128d value)
        {
            const __m128d magnitude = _mm_and_pd(value, absMask);
            return _mm_movemask_pd(_mm_and_pd(_mm_cmpgt_pd(magnitude, minimum),
                                              _mm_cmplt_pd(magnitude, maximum)));
        };
        const uint32_t normal = static_cast<uint32_t>(inside(lanes.low) | (inside(lanes.high) << 2));
        return (normal & dest) == dest;
    }

    uint32_t signMask(const WideLanes &lanes)
    {
        return static_cast<uint32_t>(_mm_movemask_pd(lanes.low) | (_mm_movemask_pd(lanes.high) << 2));
    }

    // Sticky bits of the products behind a product-sum.
    uint32_t productStickyBits(const WideLanes &s, const WideLanes &t, uint32_t lanes)
    {
        const WideLanes product{_mm_mul_pd(s.low, t.low), _mm_mul_pd(s.high, t.high)};
        if (allStrictlyNormal(product, lanes))
            return (signMask(product) & lanes) != 0u ? 0x2u : 0u;
        // A float product is exact in double, so it needs no limit fallback.
        return statusBits(classify(product), lanes);
    }

    WideLanes exactLanes(FmacKind kind, const WideLanes &s, const WideLanes &t, const WideLanes &acc)
    {
        const auto each = [&](auto op)
        { return WideLanes{op(s.low, t.low, acc.low), op(s.high, t.high, acc.high)}; };
        switch (kind)
        {
        case FmacKind::Add:
            return each([](__m128d a, __m128d b, __m128d) { return _mm_add_pd(a, b); });
        case FmacKind::Sub:
            return each([](__m128d a, __m128d b, __m128d) { return _mm_sub_pd(a, b); });
        case FmacKind::MulAdd:
            return each([](__m128d a, __m128d b, __m128d c) { return _mm_add_pd(c, _mm_mul_pd(a, b)); });
        case FmacKind::MulSub:
        case FmacKind::OuterSub:
            return each([](__m128d a, __m128d b, __m128d c) { return _mm_sub_pd(c, _mm_mul_pd(a, b)); });
        default:
            return each([](__m128d a, __m128d b, __m128d) { return _mm_mul_pd(a, b); });
        }
    }
}

namespace vu1flags
{
    bool classifyFmacSimd(const VU1State &state, uint32_t upper, uint8_t dest,
                          float result[4], FmacFlagWords &words)
    {
        const FmacForm form = decodeFmacForm(upper);
        if (form.kind == FmacKind::Other)
            return false;
        const uint32_t lanes = reverseLanes(dest);
        const bool singleOp = form.kind == FmacKind::Add || form.kind == FmacKind::Sub ||
                              form.kind == FmacKind::Mul;
        uint32_t negativeResult = 0u;
        if (singleOp && vu1lanes::singleResultIsNormal(_mm_loadu_ps(result), lanes, negativeResult))
        {
            words = {reverseLanes(negativeResult) << 4, negativeResult != 0u ? 0x2u : 0u, 0u};
            return true;
        }
        const bool outer = form.kind == FmacKind::OuterMul || form.kind == FmacKind::OuterSub;
        __m128 vs = normalizeOperands(_mm_loadu_ps(state.vf[(upper >> 11) & 0x1Fu]));
        __m128 vt = sourceOperand(state, upper, form);
        if (outer)
        {
            vs = _mm_shuffle_ps(vs, vs, _MM_SHUFFLE(3, 0, 2, 1));
            vt = _mm_shuffle_ps(vt, vt, _MM_SHUFFLE(3, 1, 0, 2));
        }
        const WideLanes s = widen(vs);
        const WideLanes t = widen(vt);
        WideLanes exact = exactLanes(form.kind, s, t, widen(normalizeOperands(_mm_loadu_ps(state.acc))));
        if (outer) // the w lane of an outer product is always +0
            exact.high = _mm_move_sd(_mm_setzero_pd(), exact.high);

        const bool productSum = form.kind == FmacKind::MulAdd || form.kind == FmacKind::MulSub ||
                                form.kind == FmacKind::OuterSub;
        if (allStrictlyNormal(exact, lanes))
        {
            const uint32_t negative = signMask(exact) & lanes;
            words.mac = reverseLanes(negative) << 4;
            words.status = negative != 0u ? 0x2u : 0u;
            words.sticky = productSum ? productStickyBits(s, t, lanes) : 0u;
            return true;
        }
        const LaneClasses classes = classify(exact);
        // Rounding is monotonic, so only a sum landing exactly on a limit can
        // classify differently from long double.
        if ((classes.onLimit & lanes) != 0u)
            return false;
        patchSpecialLanes(result, classes, lanes);
        words.mac = reverseLanes((classes.zero | classes.under) & lanes) |
                    (reverseLanes(classes.sign & lanes) << 4) |
                    (reverseLanes(classes.under & lanes) << 8) |
                    (reverseLanes(classes.over & lanes) << 12);
        words.status = statusBits(classes, lanes);
        words.sticky = productSum ? productStickyBits(s, t, lanes) : 0u;
        return true;
    }
}
