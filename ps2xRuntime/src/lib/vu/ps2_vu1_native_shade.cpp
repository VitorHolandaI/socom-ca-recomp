#include "ps2_vu1_native_loops.h"
#include "ps2_vu1_native_math.h"

namespace
{
    using namespace vu1native::math;

    constexpr uint32_t kFogPointQword = 28u, kFogScaleQword = 29u;
    constexpr uint32_t kFogFixedPairs = 17u, kFogPairsPerTwo = 30u;
    constexpr uint32_t kClampFixedPairs = 10u, kClampPairsPerVertex = 24u;

    int32_t vertexCount(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        auto *data = const_cast<uint8_t *>(vuData);
        return loadInteger(qword(data, dataSize, state.vi[1] + 2), 2u);
    }

    // w = max(min(value, high), low), the guest MINI then MAX on one lane.
    float clampW(float value, float low, float high)
    {
        const __m128 top = _mm_min_ps(vu1lanes::splatNormalized(value), vu1lanes::splatNormalized(high));
        return _mm_cvtss_f32(_mm_max_ps(top, vu1lanes::splatNormalized(low)));
    }

    float productW(float a, float b)
    {
        return _mm_cvtss_f32(vu1lanes::normalizeOperands(
            _mm_mul_ps(vu1lanes::splatNormalized(a), vu1lanes::splatNormalized(b))));
    }

    float sumW(float a, float b)
    {
        return _mm_cvtss_f32(vu1lanes::normalizeOperands(
            _mm_add_ps(vu1lanes::splatNormalized(a), vu1lanes::splatNormalized(b))));
    }

    // vf(target).w = dot of its own xyz, built through ACC.w as the guest does.
    void dotIntoW(VU1State &state, uint32_t target)
    {
        vu1lanes::storeLanes(state.acc, product(state.vf[0], vu1lanes::splatNormalized(state.vf[target][0])), kW);
        vu1lanes::storeLanes(state.acc, accumulate(state.acc, state.vf[0], state.vf[target][1]), kW);
        vu1lanes::storeLanes(state.vf[target], accumulate(state.acc, state.vf[0], state.vf[target][2]), kW);
    }

    void differenceFromPoint(VU1State &state, uint32_t target, uint32_t source)
    {
        const __m128 point = vu1lanes::loadNormalized(state.vf[17]);
        vu1lanes::storeLanes(state.vf[target],
                             vu1lanes::normalizeOperands(
                                 _mm_sub_ps(vu1lanes::loadNormalized(state.vf[source]), point)),
                             kXYZ);
    }

    // Two vertices per turn; false when the second one is past the batch.
    bool fogPair(VU1State &state, uint8_t *vuData, uint32_t dataSize, double &lastProduct)
    {
        const __m128 scale = vu1lanes::loadNormalized(state.vf[18]);
        vu1lanes::storeLanes(state.vf[26], product(state.vf[22], scale), kXYZ);
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 6);
        vu1lanes::storeLanes(state.vf[27], product(state.vf[23], scale), kXYZ);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + 6);
        state.vf[14][3] = sumW(state.vf[14][3], state.vf[17][3]);
        load(state.vf[20], qword(vuData, dataSize, state.vi[3]), kXYZW);
        state.vf[15][3] = sumW(state.vf[15][3], state.vf[17][3]);
        load(state.vf[21], qword(vuData, dataSize, state.vi[3] + 3), kXYZW);
        dotIntoW(state, 26u);
        state.vf[14][3] = _mm_cvtss_f32(
            _mm_min_ps(vu1lanes::splatNormalized(state.vf[14][3]), _mm_set1_ps(255.0f)));
        load(state.vf[24], qword(vuData, dataSize, state.vi[4] + 2), kXYZW);
        state.vf[15][3] = _mm_cvtss_f32(
            _mm_min_ps(vu1lanes::splatNormalized(state.vf[15][3]), _mm_set1_ps(255.0f)));
        load(state.vf[25], qword(vuData, dataSize, state.vi[4] + 5), kXYZW);
        load(state.vf[30], qword(vuData, dataSize, state.vi[4]), kXYZW);
        load(state.vf[31], qword(vuData, dataSize, state.vi[4] + 3), kXYZW);
        dotIntoW(state, 27u);
        state.i = 1.0f;
        state.vf[26][3] = _mm_cvtss_f32(_mm_min_ps(vu1lanes::splatNormalized(state.vf[26][3]), _mm_set1_ps(1.0f)));
        state.vf[14][3] = _mm_cvtss_f32(_mm_max_ps(vu1lanes::splatNormalized(state.vf[14][3]),
                                                   vu1lanes::splatNormalized(state.vf[0][0])));
        state.vf[15][3] = _mm_cvtss_f32(_mm_max_ps(vu1lanes::splatNormalized(state.vf[15][3]),
                                                   vu1lanes::splatNormalized(state.vf[0][0])));
        state.vf[27][3] = _mm_cvtss_f32(_mm_min_ps(vu1lanes::splatNormalized(state.vf[27][3]), _mm_set1_ps(1.0f)));
        state.vf[28][3] = clampW(state.vf[26][3], state.vf[0][0], 1.0f);
        state.vf[29][3] = clampW(state.vf[27][3], state.vf[0][0], 1.0f);
        differenceFromPoint(state, 22u, 20u);
        differenceFromPoint(state, 23u, 21u);
        state.vi[9] = static_cast<int16_t>(state.vi[9] - 2);
        state.vf[14][3] = productW(state.vf[14][3], state.vf[28][3]);
        lastProduct = wide(state.vf[15][3]) * wide(state.vf[29][3]);
        state.vf[15][3] = productW(state.vf[15][3], state.vf[29][3]);
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 4) + 12u, &state.vf[14][3], 4u);
        if (state.vi[9] < 0)
            return false;
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 1) + 12u, &state.vf[15][3], 4u);
        state.vf[14][3] = productW(state.vf[30][3], state.vf[18][3]);
        lastProduct = wide(state.vf[31][3]) * wide(state.vf[18][3]);
        state.vf[15][3] = productW(state.vf[31][3], state.vf[18][3]);
        return state.vi[9] > 0;
    }

    // Scales one colour down so its largest channel is 255.
    void clampOne(VU1State &state, uint8_t *vuData, uint32_t dataSize, uint32_t &lastFmac)
    {
        const __m128 overshoot = vu1lanes::normalizeOperands(
            _mm_sub_ps(vu1lanes::loadNormalized(state.vf[28]), vu1lanes::loadNormalized(state.vf[24])));
        vu1lanes::storeLanes(state.vf[27], overshoot, kXYZ);
        lastFmac = 27u;
        state.vi[7] = 224; // sign flags of x, y and z
        state.vf[17][1] = _mm_cvtss_f32(_mm_max_ps(vu1lanes::splatNormalized(state.vf[24][1]),
                                                   vu1lanes::splatNormalized(state.vf[24][2])));
        std::memcpy(state.vf[25], state.vf[24], kQwordBytes);
        state.vi[9] = static_cast<int16_t>(state.vi[9] - 1);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + 3);
        const uint32_t negative = static_cast<uint32_t>(_mm_movemask_ps(overshoot)) & kXYZ;
        state.vi[11] = static_cast<int32_t>(vu1lanes::macSignBits(negative));
        state.vf[17][0] = _mm_cvtss_f32(_mm_max_ps(vu1lanes::splatNormalized(state.vf[25][0]),
                                                   vu1lanes::splatNormalized(state.vf[17][1])));
        load(state.vf[24], qword(vuData, dataSize, state.vi[4] + 1), kXYZW);
        if (state.vi[11] <= 0)
            return;
        state.q = _mm_cvtss_f32(vu1lanes::normalizeOperands(
            _mm_div_ss(vu1lanes::splatNormalized(state.vf[28][0]), vu1lanes::splatNormalized(state.vf[17][0]))));
        state.status &= 0xFCFu; // a divisor above 255 raises neither D nor I
        vu1lanes::storeLanes(state.vf[26], product(state.vf[25], vu1lanes::splatNormalized(state.q)), kXYZ);
        lastFmac = 26u;
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 2), state.vf[26], 12u);
    }
}

namespace vu1native::loops
{
    std::optional<uint32_t> fogCycles(const VU1State &, const uint8_t *vuData, uint32_t dataSize,
                                      int32_t vertices)
    {
        if (vuData == nullptr || dataSize < (kOutputQword + kMaxVertices * 3u) * kQwordBytes)
            return std::nullopt;
        if (vertices < 1 || vertices > static_cast<int32_t>(kMaxVertices))
            return std::nullopt;
        return kFogFixedPairs + kFogPairsPerTwo * static_cast<uint32_t>((vertices + 1) / 2);
    }

    // From pair 0B48, with the cursors already set.
    void fog(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const vu1native::math::FlushingDenormals flush;
        load(state.vf[17], qword(vuData, dataSize, kFogPointQword), kXYZW);
        load(state.vf[18], qword(vuData, dataSize, kFogScaleQword), kXYZW);
        load(state.vf[20], qword(vuData, dataSize, state.vi[3]), kXYZW);
        load(state.vf[21], qword(vuData, dataSize, state.vi[3] + 3), kXYZW);
        load(state.vf[24], qword(vuData, dataSize, state.vi[4] + 2), kXYZW);
        load(state.vf[25], qword(vuData, dataSize, state.vi[4] + 5), kXYZW);
        load(state.vf[30], qword(vuData, dataSize, state.vi[4]), kXYZW);
        load(state.vf[31], qword(vuData, dataSize, state.vi[4] + 3), kXYZW);
        differenceFromPoint(state, 22u, 20u);
        differenceFromPoint(state, 23u, 21u);
        state.vf[14][3] = productW(state.vf[30][3], state.vf[18][3]);
        state.vf[15][3] = productW(state.vf[31][3], state.vf[18][3]);
        double lastProduct = 0.0;
        while (fogPair(state, vuData, dataSize, lastProduct))
        {
        }
        const double exact[4] = {0.0, 0.0, 0.0, lastProduct};
        setFlags(state, exact, kW);
        }

    std::optional<uint32_t> clampCycles(const VU1State &, const uint8_t *vuData, uint32_t dataSize,
                                        int32_t vertices)
    {
        if (vuData == nullptr || dataSize < (kOutputQword + kMaxVertices * 3u) * kQwordBytes)
            return std::nullopt;
        if (vertices < 1 || vertices > static_cast<int32_t>(kMaxVertices))
            return std::nullopt;
        return kClampFixedPairs + kClampPairsPerVertex * static_cast<uint32_t>(vertices);
    }

    // From pair 11A8, with vi4 and vi9 already set.
    void clampStream(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const vu1native::math::FlushingDenormals flush;
        state.i = 255.0f;
        vu1lanes::storeLanes(state.vf[28], sum(state.vf[0], vu1lanes::splatNormalized(state.i)), kXYZ);
        load(state.vf[24], qword(vuData, dataSize, state.vi[4] + 1), kXYZW);
        uint32_t lastFmac = 27u;
        float scaledFrom[4] = {};
        do
        {
            clampOne(state, vuData, dataSize, lastFmac);
        } while (state.vi[9] > 0);
        // MAC of whichever FMAC ran last: the subtraction or the scaling.
        std::memcpy(scaledFrom, lastFmac == 27u ? state.vf[27] : state.vf[26], sizeof(scaledFrom));
        const double exact[4] = {wide(scaledFrom[0]), wide(scaledFrom[1]), wide(scaledFrom[2]), 0.0};
        setFlags(state, exact, kXYZ);
    }
}

namespace vu1native
{
    std::optional<uint32_t> fogCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < kQwordBytes)
            return std::nullopt;
        return loops::fogCycles(state, vuData, dataSize, vertexCount(state, vuData, dataSize));
    }

    void fogVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        state.vi[9] = static_cast<int16_t>(vertexCount(state, vuData, dataSize));
        state.vi[3] = static_cast<int16_t>(state.vi[1] + 4);
        state.vi[4] = kOutputQword;
        loops::fog(state, vuData, dataSize);
    }

    std::optional<uint32_t> clampCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < kQwordBytes)
            return std::nullopt;
        return loops::clampCycles(state, vuData, dataSize, vertexCount(state, vuData, dataSize));
    }

    void clampColours(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        state.vi[4] = kOutputQword;
        state.vi[9] = static_cast<int16_t>(vertexCount(state, vuData, dataSize));
        loops::clampStream(state, vuData, dataSize);
    }
}
