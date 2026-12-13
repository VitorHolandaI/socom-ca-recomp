#include "ps2_vu1_native_loops.h"
#include "ps2_vu1_native_math.h"

namespace
{
    using namespace vu1native::math;

    constexpr uint32_t kIntensityQword = 27u, kColourScaleQword = 38u;
    constexpr uint32_t kFixedPairs = 28u, kPairsPerTwo = 30u;

    // ACC = a * x + b * y, vf(target) = ACC + c * z.
    void transformInto(VU1State &state, uint32_t target, uint32_t a, uint32_t b, uint32_t c,
                       float x, float y, float z)
    {
        _mm_storeu_ps(state.acc, product(state.vf[a], vu1lanes::splatNormalized(x)));
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[b], y));
        _mm_storeu_ps(state.vf[target], accumulate(state.acc, state.vf[c], z));
    }

    // Normal components live in q0.w and q1.zw of a prepared vertex.
    void lightAmounts(VU1State &state, uint32_t target, uint32_t q0, uint32_t q1)
    {
        transformInto(state, target, 5u, 6u, 7u, state.vf[q0][3], state.vf[q1][2], state.vf[q1][3]);
    }

    void noNegativeLight(VU1State &state, uint32_t target)
    {
        const __m128 value = vu1lanes::loadNormalized(state.vf[target]);
        vu1lanes::storeLanes(state.vf[target],
                             _mm_max_ps(value, vu1lanes::splatNormalized(state.vf[0][0])), kXYZ);
    }

    // vf(result) = colour already there + lights * amounts + ambient.
    void shadeVertex(VU1State &state, uint32_t result, uint32_t amounts, uint32_t colour)
    {
        _mm_storeu_ps(state.acc, product(state.vf[13], vu1lanes::splatNormalized(state.vf[amounts][0])));
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[14], state.vf[amounts][1]));
        _mm_storeu_ps(state.acc, accumulate(state.acc, state.vf[15], state.vf[amounts][2]));
        vu1lanes::storeLanes(state.acc, accumulate(state.acc, state.vf[16], state.vf[0][3]), kXYZ);
        vu1lanes::storeLanes(state.acc, product(state.vf[0], vu1lanes::splatNormalized(state.vf[0][0])), kW);
        _mm_storeu_ps(state.vf[result], accumulate(state.acc, state.vf[colour], state.vf[0][3]));
    }

    // The three light colours scaled by the batch intensity, plus ambient.
    void prepareLights(VU1State &state)
    {
        const __m128 intensity = vu1lanes::splatNormalized(state.vf[31][1]);
        for (uint32_t light = 0u; light < 3u; ++light)
            _mm_storeu_ps(state.vf[13u + light], product(state.vf[9u + light], intensity));
        const __m128 scale = vu1lanes::loadNormalized(state.vf[26]);
        vu1lanes::storeLanes(state.vf[16], product(state.vf[12], scale), kXYZ);
        for (uint32_t light = 0u; light < 3u; ++light)
            vu1lanes::storeLanes(state.vf[13u + light], product(state.vf[13u + light], scale), kXYZ);
    }

    void lightTwo(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        load(state.vf[17], qword(vuData, dataSize, state.vi[4] - 5), kXYZW);
        load(state.vf[28], qword(vuData, dataSize, state.vi[4] - 2), kXYZW);
        state.vi[9] = static_cast<int16_t>(state.vi[9] - 2);
        load(state.vf[18], qword(vuData, dataSize, state.vi[3] - 4), kXYZW);
        load(state.vf[19], qword(vuData, dataSize, state.vi[3] - 1), kXYZW);
        shadeVertex(state, 24u, 29u, 17u);
        load(state.vf[20], qword(vuData, dataSize, state.vi[3]), kXYZW);
        load(state.vf[21], qword(vuData, dataSize, state.vi[3] + 1), kXYZW);
        load(state.vf[22], qword(vuData, dataSize, state.vi[3] + 3), kXYZW);
        load(state.vf[23], qword(vuData, dataSize, state.vi[3] + 4), kXYZW);
        shadeVertex(state, 25u, 30u, 28u);
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 6);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + 6);
        lightAmounts(state, 29u, 20u, 21u);
        lightAmounts(state, 30u, 22u, 23u);
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 11), state.vf[24], kQwordBytes);
        std::memcpy(qword(vuData, dataSize, state.vi[4] - 8), state.vf[25], kQwordBytes);
    }
}

namespace vu1native::loops
{
    std::optional<uint32_t> lightCycles(const VU1State &, const uint8_t *vuData, uint32_t dataSize,
                                        int32_t vertices)
    {
        if (vuData == nullptr || dataSize < (kOutputQword + kMaxVertices * 3u) * kQwordBytes)
            return std::nullopt;
        if (vertices < 1 || vertices > static_cast<int32_t>(kMaxVertices))
            return std::nullopt;
        return kFixedPairs + kPairsPerTwo * static_cast<uint32_t>((vertices + 1) / 2);
    }

    // From pair 0FB0; the caller has loaded vf31, the batch intensity.
    void light(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const vu1native::math::FlushingDenormals flush;
        load(state.vf[26], qword(vuData, dataSize, kColourScaleQword), kXYZW);
        load(state.vf[20], qword(vuData, dataSize, state.vi[3]), kXYZW);
        load(state.vf[21], qword(vuData, dataSize, state.vi[3] + 1), kXYZW);
        load(state.vf[22], qword(vuData, dataSize, state.vi[3] + 3), kXYZW);
        load(state.vf[23], qword(vuData, dataSize, state.vi[3] + 4), kXYZW);
        prepareLights(state);
        lightAmounts(state, 29u, 20u, 21u);
        lightAmounts(state, 30u, 22u, 23u);
        state.vi[3] = static_cast<int16_t>(state.vi[3] + 6);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + 6);
        noNegativeLight(state, 29u);
        noNegativeLight(state, 30u);
        state.i = 128.0f;
        do
        {
            lightTwo(state, vuData, dataSize);
            // The last FMAC is the second amount; its flags are what remain.
            double exact[4];
            for (uint32_t lane = 0u; lane < 4u; ++lane)
                exact[lane] = wide(state.acc[lane]) + wide(state.vf[7][lane]) * wide(state.vf[23][3]);
            setFlags(state, exact, kXYZW);
            noNegativeLight(state, 29u);
            noNegativeLight(state, 30u);
        } while (state.vi[9] > 0);
    }
}

namespace vu1native
{
    std::optional<uint32_t> lightCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < kQwordBytes)
            return std::nullopt;
        auto *data = const_cast<uint8_t *>(vuData);
        return loops::lightCycles(state, vuData, dataSize,
                                  loadInteger(qword(data, dataSize, state.vi[1] + 2), 2u));
    }

    void lightVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        load(state.vf[31], qword(vuData, dataSize, kIntensityQword), kXYZW);
        state.vi[3] = static_cast<int16_t>(state.vi[1] + 4);
        state.vi[4] = kOutputQword;
        state.vi[9] = loadInteger(qword(vuData, dataSize, state.vi[1] + 2), 2u);
        loops::light(state, vuData, dataSize);
    }
}
