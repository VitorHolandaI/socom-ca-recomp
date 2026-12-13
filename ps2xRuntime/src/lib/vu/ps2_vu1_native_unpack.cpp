#include "runtime/ps2_vu1_native.h"

#include "ps2_vu1_native_math.h"

namespace
{
    using namespace vu1native::math;

    constexpr uint32_t kFixedPairs = 24u, kPairsPerTwo = 17u, kPairsPerFace = 15u;
    constexpr int32_t kMaxPrepared = 256, kMaxTriangles = 128;
    constexpr float kFixed0 = 1.0f, kFixed4 = 16.0f, kFixed12 = 4096.0f, kFixed15 = 32768.0f;

    // ITOF reads the raw bits as an integer; lanes with x in bit 0.
    void toFloat(VU1State &state, uint32_t target, uint32_t source, float divisor, uint32_t lanes)
    {
        float converted[4];
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            int32_t fixed = 0;
            std::memcpy(&fixed, &state.vf[source][lane], sizeof(fixed));
            converted[lane] = static_cast<float>(fixed) / divisor;
        }
        vu1lanes::storeLanes(state.vf[target], _mm_loadu_ps(converted), lanes);
    }

    // Command 94 shifts the positions by vf27.xyz, command 96 scales them by
    // vf27.w; `exact` keeps what the flags of that FMAC are judged on.
    void placePosition(VU1State &state, uint32_t target, bool scaled, double (&exact)[4])
    {
        for (uint32_t lane = 0u; lane < 3u; ++lane)
        {
            const double value = wide(state.vf[target][lane]);
            exact[lane] = scaled ? value * wide(state.vf[27][3]) : value + wide(state.vf[27][lane]);
        }
        const __m128 offset = scaled ? vu1lanes::splatNormalized(state.vf[27][3])
                                     : vu1lanes::loadNormalized(state.vf[27]);
        const __m128 placed = scaled ? product(state.vf[target], offset) : sum(state.vf[target], offset);
        vu1lanes::storeLanes(state.vf[target], placed, kXYZ);
    }

    void storeRegister(VU1State &state, uint8_t *vuData, uint32_t dataSize, uint32_t reg, int32_t at)
    {
        std::memcpy(qword(vuData, dataSize, at), state.vf[reg], kQwordBytes);
    }

    void loadRegister(VU1State &state, const uint8_t *vuData, uint32_t dataSize, uint32_t reg, int32_t at)
    {
        load(state.vf[reg], qword(const_cast<uint8_t *>(vuData), dataSize, at), kXYZW);
    }

    // Two vertices per turn; false when the second one is past the batch.
    bool unpackPair(VU1State &state, uint8_t *vuData, uint32_t dataSize, bool scaled, double (&exact)[4])
    {
        const float position = scaled ? kFixed15 : kFixed4;
        state.vi[9] = static_cast<int16_t>(state.vi[9] - 2);
        storeRegister(state, vuData, dataSize, 21u, state.vi[3] - 6);
        toFloat(state, 21u, 20u, position, kXYZ);
        storeRegister(state, vuData, dataSize, 31u, state.vi[3] - 5);
        toFloat(state, 31u, 30u, kFixed15, kZ | kW);
        storeRegister(state, vuData, dataSize, 22u, state.vi[3] - 4);
        if (state.vi[9] < 0)
            return false;
        storeRegister(state, vuData, dataSize, 25u, state.vi[3] - 3);
        toFloat(state, 25u, 26u, position, kXYZ);
        storeRegister(state, vuData, dataSize, 17u, state.vi[3] - 2);
        toFloat(state, 17u, 18u, kFixed15, kZ | kW);
        storeRegister(state, vuData, dataSize, 23u, state.vi[3] - 1);
        placePosition(state, 21u, scaled, exact);
        placePosition(state, 25u, scaled, exact);
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 6);
        toFloat(state, 25u, 26u, kFixed15, kW);
        loadRegister(state, vuData, dataSize, 19u, state.vi[3] - 4);
        toFloat(state, 17u, 18u, kFixed12, kXY);
        loadRegister(state, vuData, dataSize, 24u, state.vi[3] - 1);
        toFloat(state, 21u, 20u, kFixed15, kW);
        loadRegister(state, vuData, dataSize, 20u, state.vi[3]);
        toFloat(state, 31u, 30u, kFixed12, kXY);
        loadRegister(state, vuData, dataSize, 30u, state.vi[3] + 1);
        toFloat(state, 22u, 19u, kFixed0, kXYZW);
        loadRegister(state, vuData, dataSize, 26u, state.vi[3] + 3);
        toFloat(state, 23u, 24u, kFixed0, kXYZW);
        loadRegister(state, vuData, dataSize, 18u, state.vi[3] + 4);
        return state.vi[9] > 0;
    }

    void unpack(VU1State &state, uint8_t *vuData, uint32_t dataSize, bool scaled)
    {
        const vu1native::math::FlushingDenormals flush;
        const float position = scaled ? kFixed15 : kFixed4;
        const int32_t top = state.vi[1];
        state.vi[3] = static_cast<int16_t>(top + 4);
        state.vi[9] = loadInteger(qword(vuData, dataSize, top + 2), 2u);
        loadRegister(state, vuData, dataSize, 27u, top + 3);
        constexpr uint32_t kFirst[6] = {20u, 30u, 19u, 26u, 18u, 24u};
        for (uint32_t part = 0u; part < 6u; ++part)
            loadRegister(state, vuData, dataSize, kFirst[part], state.vi[3] + static_cast<int32_t>(part));
        toFloat(state, 21u, 20u, position, kXYZ);
        toFloat(state, 31u, 30u, kFixed15, kZ | kW);
        toFloat(state, 22u, 19u, kFixed0, kXYZW);
        toFloat(state, 25u, 26u, position, kXYZ);
        toFloat(state, 17u, 18u, kFixed15, kZ | kW);
        toFloat(state, 23u, 24u, kFixed0, kXYZW);
        double exact[4] = {};
        placePosition(state, 21u, scaled, exact);
        placePosition(state, 25u, scaled, exact);
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 6);
        toFloat(state, 25u, 26u, kFixed15, kW);
        toFloat(state, 17u, 18u, kFixed12, kXY);
        toFloat(state, 21u, 20u, kFixed15, kW);
        loadRegister(state, vuData, dataSize, 20u, state.vi[3]);
        toFloat(state, 31u, 30u, kFixed12, kXY);
        loadRegister(state, vuData, dataSize, 30u, state.vi[3] + 1);
        loadRegister(state, vuData, dataSize, 26u, state.vi[3] + 3);
        loadRegister(state, vuData, dataSize, 18u, state.vi[3] + 4);
        while (unpackPair(state, vuData, dataSize, scaled, exact))
        {
        }
        setFlags(state, exact, kXYZ);
    }

    // vf29 = cross product of the two edges leaving the second corner.
    void faceNormal(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const __m128 corner = vu1lanes::loadNormalized(state.vf[18]);
        vu1lanes::storeLanes(state.vf[26], vu1lanes::normalizeOperands(
                                               _mm_sub_ps(vu1lanes::loadNormalized(state.vf[17]), corner)), kXYZ);
        state.vi[13] = static_cast<int16_t>(state.vi[13] - 1);
        vu1lanes::storeLanes(state.vf[28], vu1lanes::normalizeOperands(
                                               _mm_sub_ps(vu1lanes::loadNormalized(state.vf[19]), corner)), kXYZ);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + 2);
        const uint8_t *entry = qword(vuData, dataSize, state.vi[4]);
        for (uint32_t index = 0u; index < 3u; ++index)
            state.vi[5u + index] = loadInteger(entry, index);
        const __m128 a = vu1lanes::loadNormalized(state.vf[28]);
        const __m128 b = vu1lanes::loadNormalized(state.vf[26]);
        const __m128 aYzx = _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1));
        const __m128 bZxy = _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 1, 0, 2));
        vu1lanes::storeLanes(state.acc, vu1lanes::normalizeOperands(_mm_mul_ps(aYzx, bZxy)), kXYZ);
        const __m128 bYzx = _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1));
        const __m128 aZxy = _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 1, 0, 2));
        const __m128 rawAcc = _mm_loadu_ps(state.acc);
        const __m128 acc = vu1lanes::normalizeOperands(rawAcc);
        const __m128 negated = _mm_xor_ps(bYzx, _mm_set1_ps(-0.0f));
        __m128 normal = addProduct(acc, negated, aZxy);
        if ((vu1lanes::sumKeepsRangeLanes(normal, rawAcc) & kXYZ) != kXYZ)
            normal = patchSpecialSums(normal, acc, negated, aZxy);
        float s[4], t[4], base[4];
        _mm_storeu_ps(s, negated);
        _mm_storeu_ps(t, aZxy);
        _mm_storeu_ps(base, acc);
        double exact[4] = {};
        for (uint32_t lane = 0u; lane < 3u; ++lane)
            exact[lane] = static_cast<double>(base[lane]) +
                          static_cast<double>(s[lane]) * static_cast<double>(t[lane]);
        setFlags(state, exact, kXYZ);
        vu1lanes::storeLanes(state.vf[29], vu1lanes::normalizeOperands(normal), kXYZ);
    }

    void loadCorners(VU1State &state, uint8_t *vuData, uint32_t dataSize, uint32_t first)
    {
        for (uint32_t corner = first; corner < 3u; ++corner)
        {
            state.vi[5u + corner] = static_cast<int16_t>(state.vi[5u + corner] + state.vi[3]);
            loadRegister(state, vuData, dataSize, 17u + corner, state.vi[5u + corner]);
        }
    }

    int32_t headerCount(const VU1State &state, const uint8_t *vuData, uint32_t dataSize, uint32_t lane)
    {
        return loadInteger(qword(const_cast<uint8_t *>(vuData), dataSize, state.vi[1] + 2), lane);
    }

    std::optional<uint32_t> unpackCyclesOf(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < 64u)
            return std::nullopt;
        const int32_t vertices = headerCount(state, vuData, dataSize, 2u);
        if (vertices < 1 || vertices > kMaxPrepared)
            return std::nullopt;
        return kFixedPairs + kPairsPerTwo * static_cast<uint32_t>((vertices + 1) / 2);
    }
}

namespace vu1native
{
    std::optional<uint32_t> unpackCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        return unpackCyclesOf(state, vuData, dataSize);
    }

    void unpackOffsetVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        unpack(state, vuData, dataSize, false);
    }

    void unpackScaledVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        unpack(state, vuData, dataSize, true);
    }

    std::optional<uint32_t> normalCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < 64u)
            return std::nullopt;
        const int32_t triangles = headerCount(state, vuData, dataSize, 3u);
        if (triangles < 1 || triangles > kMaxTriangles)
            return std::nullopt;
        return kFixedPairs + kPairsPerFace * static_cast<uint32_t>(triangles);
    }

    void computeFaceNormals(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const vu1native::math::FlushingDenormals flush;
        const int32_t top = state.vi[1];
        state.vi[4] = static_cast<int16_t>(loadInteger(qword(vuData, dataSize, top + 2), 0u) + top);
        state.vi[3] = static_cast<int16_t>(top + 4);
        state.vi[13] = loadInteger(qword(vuData, dataSize, top + 2), 3u);
        for (uint32_t index = 0u; index < 3u; ++index)
            state.vi[5u + index] = loadInteger(qword(vuData, dataSize, state.vi[4]), index);
        loadCorners(state, vuData, dataSize, 0u);
        do
        {
            faceNormal(state, vuData, dataSize);
            loadCorners(state, vuData, dataSize, 0u);
            float fixed[4];
            std::memcpy(fixed, state.vf[29], sizeof(fixed));
            toFixed(fixed, kFixed15);
            std::memcpy(state.vf[29], fixed, 12u);
            storeRegister(state, vuData, dataSize, 29u, state.vi[4] - 1);
        } while (state.vi[13] > 0);
    }
}
