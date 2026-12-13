#include "ps2_vu1_native_loops.h"
#include "ps2_vu1_native_math.h"

namespace
{
    using namespace vu1native::math;

    constexpr uint32_t kColourScaleQword = 38u;
    // Pairs outside the loop (prologue and the jump back) and inside it.
    constexpr uint32_t kFixedPairs = 23u;
    constexpr uint32_t kPairsPerVertex = 12u;

    // ACC = position through the first three rows; the fourth is added last.
    void accumulatePosition(VU1State &state)
    {
        _mm_storeu_ps(state.acc, product(state.vf[1], vu1lanes::splatNormalized(state.vf[20][0])));
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[2], state.vf[20][1]));
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[3], state.vf[20][2]));
    }

    void finishPosition(VU1State &state)
    {
        _mm_storeu_ps(state.vf[27], accumulate(state.acc, state.vf[4], state.vf[0][3]));
    }

    // 1 / clip w, with the status bits DIV leaves for a zero divisor.
    float reciprocal(float w, uint32_t &statusDi)
    {
        const float divisor = _mm_cvtss_f32(vu1lanes::splatNormalized(w));
        statusDi = 0u;
        if (divisor == 0.0f)
        {
            statusDi = 0x20u;
            return std::signbit(divisor) ? -std::numeric_limits<float>::max()
                                         : std::numeric_limits<float>::max();
        }
        return _mm_cvtss_f32(vu1lanes::normalizeOperands(_mm_set1_ps(1.0f / divisor)));
    }

    void carry(VU1State &state, uint32_t target, uint32_t source)
    {
        _mm_storeu_ps(state.vf[target], sum(state.vf[source], vu1lanes::splatNormalized(state.vf[0][0])));
    }

    void writeQ(VU1State &state, float q)
    {
        vu1lanes::storeLanes(state.vf[17], sum(state.vf[0], vu1lanes::splatNormalized(q)), kXYZ);
    }

    // Pairs 0988..0A10: constants and the first two vertices in flight.
    void startPipeline(VU1State &state, uint8_t *vuData, uint32_t dataSize, float &q, uint32_t &statusDi)
    {
        load(state.vf[20], qword(vuData, dataSize, state.vi[3]), kXYZW);
        load(state.vf[30], qword(vuData, dataSize, state.vi[3] + 1), kXY);
        load(state.vf[18], qword(vuData, dataSize, kColourScaleQword), kXYZW);
        accumulatePosition(state);
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 3);
        finishPosition(state);
        load(state.vf[20], qword(vuData, dataSize, state.vi[3]), kXYZW);
        vu1lanes::storeLanes(state.vf[30], sum(state.vf[0], vu1lanes::splatNormalized(state.vf[0][3])), kZ);
        state.i = 254.0f;
        vu1lanes::storeLanes(state.vf[26], sum(state.vf[0], vu1lanes::splatNormalized(state.i)), kW);
        carry(state, 28u, 27u);
        q = reciprocal(state.vf[27][3], statusDi);
        accumulatePosition(state);
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 3);
        finishPosition(state);
        load(state.vf[20], qword(vuData, dataSize, state.vi[3]), kXYZW);
        carry(state, 29u, 28u);
        writeQ(state, q);
        carry(state, 28u, 27u);
    }

    // Pairs 0A18..0A78, in guest order: later vertices overlap earlier ones.
    void emitVertex(VU1State &state, uint8_t *vuData, uint32_t dataSize, float &q, uint32_t &statusDi)
    {
        q = reciprocal(state.vf[27][3], statusDi);
        vu1lanes::storeLanes(state.vf[31], product(state.vf[0], vu1lanes::splatNormalized(state.vf[29][3])), kW);
        load(state.vf[24], qword(vuData, dataSize, state.vi[3] - 4), kXYZW);
        vu1lanes::storeLanes(state.vf[26], product(state.vf[29], vu1lanes::loadNormalized(state.vf[17])), kXYZ);
        state.vi[9] = static_cast<int16_t>(state.vi[9] - 1);
        vu1lanes::storeLanes(state.vf[31], product(state.vf[30], vu1lanes::splatNormalized(state.vf[17][0])), kXYZ);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + 3);
        _mm_storeu_ps(state.acc, product(state.vf[1], vu1lanes::splatNormalized(state.vf[20][0])));
        load(state.vf[30], qword(vuData, dataSize, state.vi[3] - 2), kXY);
        vu1lanes::storeLanes(state.vf[24], product(state.vf[24], vu1lanes::loadNormalized(state.vf[18])), kXYZ);
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[2], state.vf[20][1]));
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 3);
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[3], state.vf[20][2]));
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 1), state.vf[26], kQwordBytes);
        vu1lanes::storeLanes(state.vf[24], sum(state.vf[24], vu1lanes::splatNormalized(state.vf[18][3])), kXYZ);
        finishPosition(state);
        load(state.vf[20], qword(vuData, dataSize, state.vi[3]), kXYZW);
        writeQ(state, q);
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 3), state.vf[31], kQwordBytes);
        carry(state, 29u, 28u);
        carry(state, 28u, 27u);
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 2), state.vf[24], kQwordBytes);
    }

    // MAC and current Z/S of the last FMAC, vf28 = vf27 + 0.
    void finishFlags(VU1State &state, uint32_t statusDi)
    {
        const __m128 last = _mm_loadu_ps(state.vf[28]);
        const uint32_t negative = static_cast<uint32_t>(_mm_movemask_ps(last));
        const uint32_t zero = static_cast<uint32_t>(_mm_movemask_ps(_mm_cmpeq_ps(last, _mm_setzero_ps())));
        state.mac = vu1lanes::macSignBits(negative) | vu1lanes::reverseLanes(zero);
        const uint32_t current = (zero != 0u ? 0x1u : 0u) | (negative != 0u ? 0x2u : 0u);
        state.status = (state.status & 0xFC0u) | current | statusDi | (statusDi << 6);
    }
}

namespace vu1native::loops
{
    std::optional<uint32_t> transformCycles(const VU1State &, const uint8_t *vuData, uint32_t dataSize,
                                            int32_t vertices)
    {
        // Output, constants and batch must all exist; sizes are powers of two.
        if (vuData == nullptr || dataSize < (kOutputQword + kMaxVertices * 3u) * kQwordBytes)
            return std::nullopt;
        if (vertices < 1 || vertices > static_cast<int32_t>(kMaxVertices))
            return std::nullopt;
        return kFixedPairs + kPairsPerVertex * static_cast<uint32_t>(vertices);
    }

    void transform(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const vu1native::math::FlushingDenormals flush;
        float q = 0.0f;
        uint32_t statusDi = 0u;
        startPipeline(state, vuData, dataSize, q, statusDi);
        do
        {
            emitVertex(state, vuData, dataSize, q, statusDi);
        } while (state.vi[9] > 0);
        state.q = q;
        finishFlags(state, statusDi);
    }
}

namespace vu1native
{
    std::optional<uint32_t> transformCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < kQwordBytes)
            return std::nullopt;
        const uint32_t header = (static_cast<uint32_t>(state.vi[1] + 2) * kQwordBytes) & (dataSize - 1u);
        int32_t count = 0;
        std::memcpy(&count, vuData + header + 8u, sizeof(count));
        return loops::transformCycles(state, vuData, dataSize, static_cast<int16_t>(count));
    }

    void transformVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const int32_t top = state.vi[1];
        state.vi[3] = static_cast<int16_t>(top + 4);
        state.vi[4] = kOutputQword;
        int32_t count = 0;
        std::memcpy(&count, qword(vuData, dataSize, top + 2) + 8u, sizeof(count));
        state.vi[9] = static_cast<int16_t>(count);
        loops::transform(state, vuData, dataSize);
    }
}
