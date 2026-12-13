#include "runtime/ps2_vu1_native.h"

#include "ps2_vu1_native_math.h"

namespace
{
    using namespace vu1native::math;

    constexpr uint32_t kRecordQword = 340u, kCursorQword = 339u;
    constexpr uint32_t kDetailFixedPairs = 24u, kDetailPairsPerVertex = 44u;
    constexpr uint32_t kScrollFixedPairs = 12u, kScrollPairsPerPass = 24u;
    constexpr uint32_t kScrollPairsPerVertex = 11u;
    constexpr int32_t kEmitIndex = 634, kRecordStride = 9, kMaxPasses = 8;

    // Bytes up to the EOP tag, as PATH1 walks them; nullopt if it is not a
    // packet that fits without wrapping.
    std::optional<uint32_t> packetBytes(const uint8_t *vuData, uint32_t dataSize, int32_t qwordAddress)
    {
        const uint32_t start = static_cast<uint32_t>(qwordAddress) * kQwordBytes;
        uint32_t offset = 0u;
        while (qwordAddress >= 0 && start + offset + kQwordBytes <= dataSize && offset < 4096u)
        {
            uint64_t tag = 0u;
            std::memcpy(&tag, vuData + start + offset, sizeof(tag));
            const uint64_t loops = tag & 0x7FFFu, format = (tag >> 58) & 3u;
            const uint64_t registers = ((tag >> 60) & 0xFu) != 0u ? (tag >> 60) & 0xFu : 16u;
            if (format == 3u)
                return std::nullopt;
            const uint64_t body = format == 0u ? loops * registers * 16u
                                  : format == 1u ? ((loops * registers + 1u) & ~1ull) * 8u
                                                 : loops * 16u;
            const uint64_t end = offset + 16u + body;
            if (end > 4096u || start + end > dataSize)
                return std::nullopt;
            if (((tag >> 15) & 1u) != 0u)
                return static_cast<uint32_t>(end);
            offset = static_cast<uint32_t>(end);
        }
        return std::nullopt;
    }

    int32_t vertexCount(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        auto *data = const_cast<uint8_t *>(vuData);
        return loadInteger(qword(data, dataSize, state.vi[1] + 2), 2u);
    }

    void loadRegister(VU1State &state, uint8_t *vuData, uint32_t dataSize, uint32_t reg, int32_t at)
    {
        load(state.vf[reg], qword(vuData, dataSize, at), kXYZW);
    }

    // vf(target).w = dot of its own xyz through ACC.w; returns the exact sum.
    double dotIntoW(VU1State &state, uint32_t target)
    {
        vu1lanes::storeLanes(state.acc, product(state.vf[0], vu1lanes::splatNormalized(state.vf[target][0])), kW);
        vu1lanes::storeLanes(state.acc, accumulate(state.acc, state.vf[0], state.vf[target][1]), kW);
        const double exact = wide(state.acc[3]) + wide(state.vf[0][3]) * wide(state.vf[target][2]);
        vu1lanes::storeLanes(state.vf[target], accumulate(state.acc, state.vf[0], state.vf[target][2]), kW);
        return exact;
    }

    uint32_t macOfLane(VU1State &state, double exact, uint32_t lane)
    {
        double values[4] = {};
        values[lane] = exact;
        setFlags(state, values, 1u << lane);
        return state.mac;
    }

    void multiplyW(VU1State &state, uint32_t target, float a, float b)
    {
        state.vf[target][3] = _mm_cvtss_f32(vu1lanes::normalizeOperands(
            _mm_mul_ps(vu1lanes::splatNormalized(a), vu1lanes::splatNormalized(b))));
    }

    // Texture coordinate (vf22) and clip position (vf29) of the vertex.
    void projectDetail(VU1State &state)
    {
        const float *position = state.vf[24];
        vu1lanes::storeLanes(state.vf[30], vu1lanes::normalizeOperands(_mm_sub_ps(
                                               vu1lanes::loadNormalized(state.vf[21]),
                                               vu1lanes::loadNormalized(position))), kXYZ);
        vu1lanes::storeLanes(state.acc, product(state.vf[17], vu1lanes::splatNormalized(position[0])), kXYZ);
        vu1lanes::storeLanes(state.acc, accumulate(state.acc, state.vf[18], position[1]), kXYZ);
        vu1lanes::storeLanes(state.acc, accumulate(state.acc, state.vf[19], position[2]), kXYZ);
        vu1lanes::storeLanes(state.vf[22], accumulate(state.acc, state.vf[20], state.vf[0][3]), kXYZ);
        _mm_storeu_ps(state.acc, product(state.vf[1], vu1lanes::splatNormalized(position[0])));
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[2], position[1]));
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[3], position[2]));
        _mm_storeu_ps(state.vf[29], accumulate(state.acc, state.vf[4], state.vf[0][3]));
        // Normal: q0.w, q1.z and q1.w.
        state.vf[26][0] = position[3];
        state.vf[26][1] = state.vf[25][2];
        state.vf[26][2] = state.vf[25][3];
        state.vf[26][3] = state.vf[25][3];
    }

    void sumColourIntoP(VU1State &state)
    {
        float total = 0.0f;
        for (uint32_t lane = 0u; lane < 4u; ++lane)
            total += _mm_cvtss_f32(vu1lanes::splatNormalized(state.vf[28][lane]));
        state.p = _mm_cvtss_f32(vu1lanes::normalizeOperands(_mm_set1_ps(total)));
    }

    float divide(float w, uint32_t &statusDi)
    {
        const float divisor = _mm_cvtss_f32(vu1lanes::splatNormalized(w));
        statusDi = 0u;
        if (divisor != 0.0f)
            return _mm_cvtss_f32(vu1lanes::normalizeOperands(_mm_set1_ps(1.0f / divisor)));
        statusDi = 0x20u;
        return std::signbit(divisor) ? -FLT_MAX : FLT_MAX;
    }

    // Fade of the pass: vf26.w ends as the alpha, zero when it is rejected.
    void fadeDetail(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const double height = wide(state.vf[24][1]) - wide(state.vf[19][3]);
        const double slope = wide(state.vf[27][2]) - wide(state.vf[25][2]);
        vu1lanes::storeLanes(state.vf[24], sum(state.vf[24], vu1lanes::splatNormalized(-state.vf[19][3])), kY);
        vu1lanes::storeLanes(state.vf[25], sum(state.vf[27], vu1lanes::splatNormalized(-state.vf[25][2])), kZ);
        state.vi[11] = macOfLane(state, height, 1u) == 64u ? 1 : 0;
        state.vi[13] = macOfLane(state, slope, 2u) == 32u ? 1 : 0;
        state.vi[11] &= state.vi[13];
        vu1lanes::storeLanes(state.vf[31], product(state.vf[30], vu1lanes::loadNormalized(state.vf[30])), kXYZ);
        vu1lanes::storeLanes(state.vf[30], product(state.vf[30], vu1lanes::loadNormalized(state.vf[23])), kXYZ);
        dotIntoW(state, 31u);
        const double viewDot = dotIntoW(state, 30u);
        vu1lanes::storeLanes(state.vf[24], _mm_set1_ps(state.p), kX);
        state.vf[28][3] = state.vf[23][3];
        vu1lanes::storeLanes(state.vf[29], product(state.vf[23], vu1lanes::loadNormalized(state.vf[26])), kXYZ);
        vu1lanes::storeLanes(state.vf[24], _mm_max_ps(vu1lanes::loadNormalized(state.vf[24]), _mm_setzero_ps()), kX);
        vu1lanes::storeLanes(state.vf[22], product(state.vf[22], vu1lanes::splatNormalized(state.q)), kXY);
        std::memcpy(state.vf[26], state.vf[28], kQwordBytes);
        state.vi[11] -= macOfLane(state, viewDot, 3u) == 16u ? 1 : 0;
        const double normalDot = dotIntoW(state, 29u);
        multiplyW(state, 28u, state.vf[31][3], state.vf[20][3]);
        std::memcpy(qword(vuData, dataSize, state.vi[4]), state.vf[22], 8u);
        vu1lanes::storeLanes(state.vf[24], product(state.vf[24], vu1lanes::splatNormalized(state.vf[18][3])), kX);
        state.vi[13] = std::signbit(normalDot) ? 16 : 0;
        if (state.vi[11] < 0)
            return;
        state.vf[28][3] = _mm_cvtss_f32(_mm_min_ps(vu1lanes::splatNormalized(state.vf[28][3]), _mm_set1_ps(1.0f)));
        multiplyW(state, 26u, state.vf[26][3], state.vf[24][0]);
        if (state.vi[13] > 0)
            return;
        state.vf[21][3] = _mm_cvtss_f32(vu1lanes::normalizeOperands(_mm_sub_ps(
            vu1lanes::splatNormalized(state.vf[0][3]), vu1lanes::splatNormalized(state.vf[28][3]))));
    }

    void detailVertex(VU1State &state, uint8_t *vuData, uint32_t dataSize, uint32_t &statusDi)
    {
        sumColourIntoP(state);
        projectDetail(state);
        state.q = divide(state.vf[29][3], statusDi);
        state.vf[21][3] = 0.0f;
        fadeDetail(state, vuData, dataSize);
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 3);
        loadRegister(state, vuData, dataSize, 28u, state.vi[3] + 2);
        loadRegister(state, vuData, dataSize, 24u, state.vi[3]);
        loadRegister(state, vuData, dataSize, 25u, state.vi[3] + 1);
        multiplyW(state, 26u, state.vf[26][3], state.vf[21][3]);
        multiplyW(state, 28u, state.vf[0][3], state.vf[17][3]);
        state.vi[9] = static_cast<int16_t>(state.vi[9] - 1);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + 3);
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 2) + 12u, &state.vf[26][3], 4u);
    }

    // The registers and the state packet every vertex of command 58 shares.
    void prepareDetail(VU1State &state, uint8_t *vuData, uint32_t dataSize, vu1native::PacketKicker &kicker)
    {
        state.vi[3] = static_cast<int16_t>(state.vi[1] + 4);
        state.vi[4] = vu1native::kOutputQword;
        state.vi[6] = kEmitIndex;
        state.vi[9] = static_cast<int16_t>(vertexCount(state, vuData, dataSize));
        vu1lanes::storeLanes(state.vf[27], sum(state.vf[0], vu1lanes::splatNormalized(-state.vf[0][3])), kX);
        state.vi[5] = static_cast<int16_t>(state.vi[14] + static_cast<int32_t>(kRecordQword));
        state.vi[7] = loadInteger(qword(vuData, dataSize, state.vi[5]), 3u);
        constexpr uint32_t kRecord[6] = {21u, 23u, 17u, 18u, 19u, 20u};
        for (uint32_t part = 0u; part < 6u; ++part)
            loadRegister(state, vuData, dataSize, kRecord[part], state.vi[5] + static_cast<int32_t>(part));
        state.vi[5] = static_cast<int16_t>(state.vi[5] + 6);
        loadRegister(state, vuData, dataSize, 28u, state.vi[3] + 2);
        loadRegister(state, vuData, dataSize, 24u, state.vi[3]);
        loadRegister(state, vuData, dataSize, 25u, state.vi[3] + 1);
        state.vi[14] = static_cast<int16_t>(state.vi[14] + state.vi[7]);
        vu1lanes::storeLanes(state.vf[23], product(state.vf[23], vu1lanes::splatNormalized(state.vf[27][0])), kXYZ);
        state.vf[27][2] = 0.5f;
        multiplyW(state, 28u, state.vf[0][3], state.vf[17][3]);
        kicker.kick(static_cast<uint32_t>(state.vi[5]),
                    *packetBytes(vuData, dataSize, state.vi[5]));
    }

    void scrollOnce(VU1State &state, uint8_t *vuData, uint32_t dataSize, vu1native::PacketKicker &kicker)
    {
        state.vi[7] = loadInteger(qword(vuData, dataSize, kCursorQword + state.vi[14]), 2u);
        state.vi[5] = static_cast<int16_t>(state.vi[14] + static_cast<int32_t>(kRecordQword));
        state.vi[14] = static_cast<int16_t>(state.vi[14] + kRecordStride);
        const uint8_t *cursor = qword(vuData, dataSize, kCursorQword);
        state.vi[3] = loadInteger(cursor, 0u);
        state.vi[4] = loadInteger(cursor, 1u);
        state.vi[9] = loadInteger(cursor, 2u);
        state.vi[7] = static_cast<int16_t>(state.vi[7] - 1);
        kicker.kick(static_cast<uint32_t>(state.vi[5]), *packetBytes(vuData, dataSize, state.vi[5]));
        loadRegister(state, vuData, dataSize, 25u, state.vi[3]);
        load(state.vf[30], qword(vuData, dataSize, state.vi[5] + 8), kX);
        do
        {
            vu1lanes::storeLanes(state.vf[25], product(state.vf[25], vu1lanes::splatNormalized(state.vf[30][0])), kXY);
            state.vi[9] = static_cast<int16_t>(state.vi[9] - 1);
            state.vi[3] = static_cast<int16_t>(state.vi[3] + 3);
            std::memcpy(qword(vuData, dataSize, state.vi[4]), state.vf[25], 8u);
            loadRegister(state, vuData, dataSize, 25u, state.vi[3]);
            state.vi[4] = static_cast<int16_t>(state.vi[4] + 3);
        } while (state.vi[9] != 0);
    }
}

namespace vu1native
{
    std::optional<uint32_t> detailCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < (kRecordQword + 64u) * kQwordBytes)
            return std::nullopt;
        const int32_t vertices = vertexCount(state, vuData, dataSize);
        if (vertices < 1 || vertices > static_cast<int32_t>(kMaxVertices))
            return std::nullopt;
        if (state.vi[14] < 0 || !packetBytes(vuData, dataSize, kRecordQword + 6 + state.vi[14]))
            return std::nullopt;
        return kDetailFixedPairs + kDetailPairsPerVertex * static_cast<uint32_t>(vertices);
    }

    void detailPass(VU1State &state, uint8_t *vuData, uint32_t dataSize, PacketKicker &kicker)
    {
        const vu1native::math::FlushingDenormals flush;
        uint32_t statusDi = 0u;
        prepareDetail(state, vuData, dataSize, kicker);
        do
        {
            detailVertex(state, vuData, dataSize, statusDi);
        } while (state.vi[9] != 0);
        state.i = 1.0f;
        const double exact[4] = {0.0, 0.0, 0.0, wide(state.vf[0][3]) * wide(state.vf[17][3])};
        setFlags(state, exact, kW);
        state.status = (state.status & ~0x30u) | statusDi | (statusDi << 6);
    }

    std::optional<uint32_t> scrollCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < (kRecordQword + 128u) * kQwordBytes)
            return std::nullopt;
        const int32_t vertices = vertexCount(state, vuData, dataSize);
        if (vertices < 1 || vertices > static_cast<int32_t>(kMaxVertices) || state.vi[14] <= 0)
            return std::nullopt;
        auto *data = const_cast<uint8_t *>(vuData);
        int32_t record = state.vi[14], left = 1, passes = 0;
        while (left != 0 && passes < kMaxPasses)
        {
            left = loadInteger(qword(data, dataSize, kCursorQword + record), 2u) - 1;
            if (left < 0 || !packetBytes(vuData, dataSize, kRecordQword + record))
                return std::nullopt;
            record += kRecordStride;
            ++passes;
        }
        if (left != 0)
            return std::nullopt;
        return kScrollFixedPairs + static_cast<uint32_t>(passes) *
                                       (kScrollPairsPerPass +
                                        kScrollPairsPerVertex * static_cast<uint32_t>(vertices));
    }

    void scrollPass(VU1State &state, uint8_t *vuData, uint32_t dataSize, PacketKicker &kicker)
    {
        const vu1native::math::FlushingDenormals flush;
        state.vi[3] = kOutputQword;
        state.vi[4] = kOutputQword;
        state.vi[6] = kEmitIndex;
        state.vi[9] = static_cast<int16_t>(vertexCount(state, vuData, dataSize));
        for (uint32_t lane = 0u; lane < 3u; ++lane)
        {
            const int32_t value = lane == 2u ? state.vi[9] : static_cast<int32_t>(kOutputQword);
            storeInteger(qword(vuData, dataSize, kCursorQword), lane, value);
        }
        do
        {
            scrollOnce(state, vuData, dataSize, kicker);
        } while (state.vi[7] != 0);
        double exact[4] = {};
        // vf25 holds the unscaled next vertex; the flags are of the last scale.
        const uint8_t *last = qword(vuData, dataSize, state.vi[4] - 3);
        for (uint32_t lane = 0u; lane < 2u; ++lane)
        {
            float value = 0.0f;
            std::memcpy(&value, last + lane * 4u, sizeof(value));
            exact[lane] = wide(value);
        }
        setFlags(state, exact, kXY);
    }
}
