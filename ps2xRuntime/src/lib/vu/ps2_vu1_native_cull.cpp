#include "runtime/ps2_vu1_native.h"

#include "ps2_vu1_native_math.h"

namespace
{
    using namespace vu1native::math;

    constexpr uint32_t kCameraQword = 30u;
    constexpr uint32_t kFixedPairs = 17u, kPairsPerTriangle = 19u;
    constexpr int32_t kMaxTriangles = 128;

    void fromFixed15(float (&reg)[4])
    {
        for (float &lane : reg)
        {
            int32_t fixed = 0;
            std::memcpy(&fixed, &lane, sizeof(fixed));
            lane = static_cast<float>(fixed) / 32768.0f;
        }
    }

    // vf27 = camera - first corner of the triangle.
    void towardCamera(VU1State &state)
    {
        const __m128 corner = vu1lanes::loadNormalized(state.vf[28]);
        _mm_storeu_ps(state.vf[27], vu1lanes::normalizeOperands(
                                        _mm_sub_ps(vu1lanes::loadNormalized(state.vf[26]), corner)));
    }

    // Marks one list entry; vf29 and vf28 already hold the next triangle's.
    void cullOne(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        _mm_storeu_ps(state.vf[30], product(state.vf[27], vu1lanes::loadNormalized(state.vf[29])));
        state.vi[8] = loadInteger(qword(vuData, dataSize, state.vi[4] + 2), 0u);
        load(state.vf[29], qword(vuData, dataSize, state.vi[4] + 3), kXYZW);
        state.vi[12] = loadInteger(qword(vuData, dataSize, state.vi[4]), 3u);
        vu1lanes::storeLanes(state.acc, product(state.vf[0], vu1lanes::splatNormalized(state.vf[30][0])), kW);
        state.vi[11] = static_cast<int16_t>(state.vi[3] + state.vi[8]);
        vu1lanes::storeLanes(state.acc, accumulate(state.acc, state.vf[0], state.vf[30][1]), kW);
        load(state.vf[28], qword(vuData, dataSize, state.vi[11]), kXYZW);
        const double exact = wide(state.acc[3]) + wide(state.vf[0][3]) * wide(state.vf[30][2]);
        vu1lanes::storeLanes(state.vf[30], accumulate(state.acc, state.vf[0], state.vf[30][2]), kW);
        state.vi[12] = static_cast<int16_t>(state.vi[12] & 32766);
        fromFixed15(state.vf[29]);
        state.vi[8] = 1;
        // The sign flag of the dot product: facing away keeps bit 0 clear.
        state.vi[13] = std::signbit(exact) ? 16 : 0;
        if (state.vi[13] == 0)
            state.vi[12] = static_cast<int16_t>(state.vi[12] | state.vi[8]);
        storeInteger(qword(vuData, dataSize, state.vi[4]), 3u, state.vi[12]);
        towardCamera(state);
        state.vi[9] = static_cast<int16_t>(state.vi[9] - 1);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + 2);
    }
}

namespace vu1native
{
    std::optional<uint32_t> cullCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < (kCameraQword + 1u) * kQwordBytes)
            return std::nullopt;
        auto *data = const_cast<uint8_t *>(vuData);
        const int32_t triangles = loadInteger(qword(data, dataSize, state.vi[1] + 2), 3u);
        if (triangles < 1 || triangles > kMaxTriangles)
            return std::nullopt;
        return kFixedPairs + kPairsPerTriangle * static_cast<uint32_t>(triangles);
    }

    void cullBackFaces(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        const vu1native::math::FlushingDenormals flush;
        const int32_t top = state.vi[1];
        state.vi[4] = loadInteger(qword(vuData, dataSize, top + 2), 0u);
        state.vi[9] = loadInteger(qword(vuData, dataSize, top + 2), 3u);
        load(state.vf[26], qword(vuData, dataSize, kCameraQword), kXYZW);
        state.vi[3] = static_cast<int16_t>(top + 4);
        state.vi[4] = static_cast<int16_t>(state.vi[4] + top);
        state.vi[8] = loadInteger(qword(vuData, dataSize, state.vi[4]), 0u);
        load(state.vf[29], qword(vuData, dataSize, state.vi[4] + 1), kXYZW);
        state.vi[5] = 16;
        state.vi[11] = static_cast<int16_t>(state.vi[3] + state.vi[8]);
        fromFixed15(state.vf[29]);
        load(state.vf[28], qword(vuData, dataSize, state.vi[11]), kXYZW);
        towardCamera(state);
        do
        {
            cullOne(state, vuData, dataSize);
        } while (state.vi[9] > 0);
        double exact[4];
        for (uint32_t lane = 0u; lane < 4u; ++lane)
            exact[lane] = wide(state.vf[26][lane]) - wide(state.vf[28][lane]);
        setFlags(state, exact, kXYZW);
    }
}
