#include "MiniTest.h"
#include "runtime/ps2_vu1_native.h"

#include <array>
#include <cstring>
#include <vector>

namespace
{
    constexpr uint32_t kDataBytes = 16384u;
    constexpr uint32_t kTop = 400u;
    constexpr int32_t kListOffset = 20;

    using Qword = std::array<float, 4>;

    void put(std::vector<uint8_t> &data, uint32_t qword, const Qword &value)
    {
        std::memcpy(data.data() + qword * 16u, value.data(), 16u);
    }

    Qword get(const std::vector<uint8_t> &data, uint32_t qword)
    {
        Qword value{};
        std::memcpy(value.data(), data.data() + qword * 16u, 16u);
        return value;
    }

    void putWords(std::vector<uint8_t> &data, uint32_t qword, const std::array<int32_t, 4> &words)
    {
        std::memcpy(data.data() + qword * 16u, words.data(), 16u);
    }

    int32_t word(const std::vector<uint8_t> &data, uint32_t qword, uint32_t lane)
    {
        int32_t value = 0;
        std::memcpy(&value, data.data() + qword * 16u + lane * 4u, sizeof(value));
        return value;
    }

    VU1State stateAtTop()
    {
        VU1State state{};
        state.vf[0][3] = 1.0f;
        state.vi[1] = kTop;
        return state;
    }

    // One vertex at the origin, one triangle facing +z and one facing -z.
    std::vector<uint8_t> twoFaces()
    {
        std::vector<uint8_t> data(kDataBytes, 0u);
        putWords(data, kTop + 2u, {kListOffset, 0, 1, 2});
        put(data, 30u, {0.0f, 0.0f, 5.0f, 0.0f});
        put(data, kTop + 4u, {0.0f, 0.0f, 0.0f, 0.0f});
        putWords(data, kTop + kListOffset, {0, 0, 0, 0});
        putWords(data, kTop + kListOffset + 1u, {0, 0, 32767, 0});
        putWords(data, kTop + kListOffset + 2u, {0, 0, 0, 1});
        putWords(data, kTop + kListOffset + 3u, {0, 0, -32768, 0});
        return data;
    }
}

void register_ps2_vu1_native_shade_tests()
{
    MiniTest::Case("PS2Vu1NativeShade", [](TestCase &tc)
    {
        tc.Run("bit 0 marks the triangles facing the camera", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            std::vector<uint8_t> data = twoFaces();
            vu1native::cullBackFaces(state, data.data(), kDataBytes);
            t.IsTrue(word(data, kTop + kListOffset, 3u) == 1, "toward the camera");
            t.IsTrue(word(data, kTop + kListOffset + 2u, 3u) == 0, "away, and the old bit is cleared");
        });

        tc.Run("fog is depth times a plane factor, both clamped", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            std::vector<uint8_t> data(kDataBytes, 0u);
            putWords(data, kTop + 2u, {0, 0, 2, 0});
            put(data, 28u, {0.0f, 0.0f, 0.0f, 10.0f}); // plane point and fog offset
            put(data, 29u, {1.0f, 0.0f, 0.0f, 2.0f});  // plane normal and fog scale
            put(data, kTop + 4u, {0.5f, 0.0f, 0.0f, 0.0f});
            put(data, kTop + 7u, {9.0f, 0.0f, 0.0f, 0.0f});
            put(data, 40u, {0.0f, 0.0f, 0.0f, 20.0f});
            put(data, 43u, {0.0f, 0.0f, 0.0f, 400.0f});
            vu1native::fogVertices(state, data.data(), kDataBytes);
            t.IsTrue(get(data, 42u)[3] == 25.0f, "(20 * 2 + 10) * 0.5");
            t.IsTrue(get(data, 45u)[3] == 255.0f, "both clamps at their top");
        });

        tc.Run("light adds to the colour already there", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            std::vector<uint8_t> data(kDataBytes, 0u);
            putWords(data, kTop + 2u, {0, 0, 1, 0});
            put(data, 27u, {0.0f, 2.0f, 0.0f, 0.0f});
            put(data, 38u, {1.0f, 1.0f, 1.0f, 0.0f});
            state.vf[5][0] = 1.0f;       // first light looks along +x
            state.vf[9][0] = 50.0f;      // and is red
            state.vf[12][1] = 7.0f;      // ambient green
            put(data, kTop + 4u, {0.0f, 0.0f, 0.0f, 1.0f}); // normal +x
            put(data, 41u, {1.0f, 2.0f, 3.0f, 4.0f});
            vu1native::lightVertices(state, data.data(), kDataBytes);
            t.IsTrue(get(data, 41u) == Qword{101.0f, 9.0f, 3.0f, 4.0f}, "1 + 50 * 2, 2 + 7");
        });

        tc.Run("integers become offset or scaled positions", [](TestCase &t)
        {
            std::vector<uint8_t> data(kDataBytes, 0u);
            putWords(data, kTop + 2u, {0, 0, 1, 0});
            put(data, kTop + 3u, {1.0f, 2.0f, 3.0f, 4.0f});
            putWords(data, kTop + 4u, {160, 320, -160, 32767});
            putWords(data, kTop + 5u, {4096, 8192, 0, 0});
            putWords(data, kTop + 6u, {10, 20, 30, 40});
            std::vector<uint8_t> scaled = data;
            VU1State state = stateAtTop();
            vu1native::unpackOffsetVertices(state, data.data(), kDataBytes);
            t.IsTrue(get(data, kTop + 4u) == Qword{11.0f, 22.0f, -7.0f, 32767.0f / 32768.0f}, "fixed 4 plus offset");
            t.IsTrue(get(data, kTop + 5u)[0] == 1.0f && get(data, kTop + 5u)[1] == 2.0f, "UV in fixed 12");
            t.IsTrue(get(data, kTop + 6u) == Qword{10.0f, 20.0f, 30.0f, 40.0f}, "colour");
            VU1State other = stateAtTop();
            vu1native::unpackScaledVertices(other, scaled.data(), kDataBytes);
            t.IsTrue(get(scaled, kTop + 4u)[0] == 160.0f / 32768.0f * 4.0f, "fixed 15 times scale");
        });

        tc.Run("the face normal is the cross product in fixed point 15", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            std::vector<uint8_t> data(kDataBytes, 0u);
            putWords(data, kTop + 2u, {kListOffset, 0, 3, 1});
            putWords(data, kTop + kListOffset, {0, 3, 6, 0});
            put(data, kTop + 4u, {0.5f, 0.0f, 0.0f, 0.0f});
            put(data, kTop + 10u, {0.0f, 0.5f, 0.0f, 0.0f});
            vu1native::computeFaceNormals(state, data.data(), kDataBytes);
            t.IsTrue(word(data, kTop + kListOffset + 1u, 2u) == -8192 &&
                         word(data, kTop + kListOffset + 1u, 0u) == 0,
                     "(v2 - v1) x (v0 - v1) = -z / 4");
        });

        tc.Run("only colours above 255 are scaled down", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            std::vector<uint8_t> data(kDataBytes, 0u);
            putWords(data, kTop + 2u, {0, 0, 2, 0});
            put(data, 41u, {510.0f, 255.0f, 0.0f, 7.0f});
            put(data, 44u, {100.0f, 200.0f, 255.0f, 8.0f});
            vu1native::clampColours(state, data.data(), kDataBytes);
            t.IsTrue(get(data, 41u) == Qword{255.0f, 127.5f, 0.0f, 7.0f}, "scaled by 255 / 510");
            t.IsTrue(get(data, 44u) == Qword{100.0f, 200.0f, 255.0f, 8.0f}, "left alone");
        });
    });
}
