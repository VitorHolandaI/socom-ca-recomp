#include "MiniTest.h"
#include "runtime/ps2_vu1_native.h"

#include <array>
#include <cfenv>
#include <cfloat>
#include <cstring>
#include <vector>

namespace
{
    constexpr uint32_t kDataBytes = 16384u;
    constexpr uint32_t kTop = 400u;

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

    // Identity rows and w = 2 for every vertex, so Q = 0.5.
    VU1State halvingState()
    {
        VU1State state{};
        state.vf[0][3] = 1.0f;
        state.vf[1][0] = 1.0f;
        state.vf[2][1] = 1.0f;
        state.vf[3][2] = 1.0f;
        state.vf[4][3] = 2.0f;
        state.vi[1] = kTop;
        return state;
    }

    std::vector<uint8_t> batchOf(int32_t vertices)
    {
        std::vector<uint8_t> data(kDataBytes, 0u);
        std::memcpy(data.data() + (kTop + 2u) * 16u + 8u, &vertices, sizeof(vertices));
        put(data, 38u, {2.0f, 2.0f, 2.0f, 1.0f});
        for (int32_t vertex = 0; vertex < vertices && vertex < 8; ++vertex)
        {
            const float base = static_cast<float>(vertex * 10);
            const uint32_t at = kTop + 4u + static_cast<uint32_t>(vertex) * 3u;
            put(data, at, {base + 4.0f, base + 6.0f, base + 8.0f, 0.0f});
            put(data, at + 1u, {1.0f, 3.0f, 0.0f, 0.0f});
            put(data, at + 2u, {10.0f, 20.0f, 30.0f, 40.0f});
        }
        return data;
    }
}

void register_ps2_vu1_native_transform_tests()
{
    MiniTest::Case("PS2Vu1NativeTransform", [](TestCase &tc)
    {
        tc.Run("each vertex gets STQ, scaled colour and divided position", [](TestCase &t)
        {
            VU1State state = halvingState();
            std::vector<uint8_t> data = batchOf(2);
            vu1native::transformVertices(state, data.data(), kDataBytes);
            t.IsTrue(get(data, 40u) == Qword{0.5f, 1.5f, 0.5f, 2.0f}, "STQ and clip w of vertex 0");
            t.IsTrue(get(data, 41u) == Qword{21.0f, 41.0f, 61.0f, 40.0f}, "colour of vertex 0");
            t.IsTrue(get(data, 42u) == Qword{2.0f, 3.0f, 4.0f, 255.0f}, "position of vertex 0");
            t.IsTrue(get(data, 45u) == Qword{7.0f, 8.0f, 9.0f, 255.0f}, "position of vertex 1");
        });

        tc.Run("registers end as the guest loop leaves them", [](TestCase &t)
        {
            VU1State state = halvingState();
            std::vector<uint8_t> data = batchOf(2);
            vu1native::transformVertices(state, data.data(), kDataBytes);
            t.IsTrue(state.vi[3] == static_cast<int32_t>(kTop + 4u + 12u), "two prologue and two loop steps");
            t.IsTrue(state.vi[4] == 46 && state.vi[9] == 0, "output cursor and count");
            t.IsTrue(state.i == 254.0f && state.q == 0.5f, "I and Q");
        });

        // The VU rounds toward zero, where an overflowing product stops at
        // FLT_MAX and would cancel against the accumulator.
        tc.Run("an overflowing product saturates like the guest", [](TestCase &t)
        {
            VU1State state = halvingState();
            state.vf[1][0] = 4.0f;
            state.vf[2][0] = -4.0f;
            std::vector<uint8_t> data = batchOf(1);
            put(data, kTop + 4u, {FLT_MAX, FLT_MAX, 0.0f, 0.0f});
            const int previous = std::fegetround();
            t.IsTrue(std::fesetround(FE_TOWARDZERO) == 0, "rounding mode");
            vu1native::transformVertices(state, data.data(), kDataBytes);
            std::fesetround(previous);
            t.IsTrue(get(data, 42u)[0] == -FLT_MAX * 0.5f, "x saturates negative");
        });

        tc.Run("odd batches stay on the compiled path", [](TestCase &t)
        {
            const VU1State state = halvingState();
            const std::vector<uint8_t> two = batchOf(2);
            t.IsTrue(vu1native::transformCycles(state, two.data(), kDataBytes) == 23u + 24u, "pairs");
            const std::vector<uint8_t> none = batchOf(0);
            t.IsTrue(!vu1native::transformCycles(state, none.data(), kDataBytes), "no vertex");
            const std::vector<uint8_t> many = batchOf(84);
            t.IsTrue(!vu1native::transformCycles(state, many.data(), kDataBytes), "buffer would overflow");
            t.IsTrue(!vu1native::transformCycles(state, two.data(), 256u), "short memory");
        });
    });
}
