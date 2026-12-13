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

    using Words = std::array<uint32_t, 4>;

    void put(std::vector<uint8_t> &data, uint32_t qword, const Words &words)
    {
        std::memcpy(data.data() + qword * 16u, words.data(), 16u);
    }

    void putFloats(std::vector<uint8_t> &data, uint32_t qword, const std::array<float, 4> &value)
    {
        std::memcpy(data.data() + qword * 16u, value.data(), 16u);
    }

    Words get(const std::vector<uint8_t> &data, uint32_t qword)
    {
        Words words{};
        std::memcpy(words.data(), data.data() + qword * 16u, 16u);
        return words;
    }

    class RecordingKicker final : public vu1native::PacketKicker
    {
    public:
        void kick(uint32_t qword, uint32_t bytes) override { kicks.push_back({qword, bytes}); }
        std::vector<std::array<uint32_t, 2>> kicks;
    };

    // Three vertices and a triangle list whose flags are `flags`, one each.
    std::vector<uint8_t> batchOf(const std::vector<uint32_t> &flags)
    {
        std::vector<uint8_t> data(kDataBytes, 0u);
        const uint32_t triangles = static_cast<uint32_t>(flags.size());
        put(data, kTop + 1u, {0u, 0x30000000u, 0x412u, 0u});
        put(data, kTop + 2u, {kListOffset, 0u, 3u, triangles});
        put(data, 329u, {290u, 300u, 0u, 0u});
        putFloats(data, 327u, {1.0f, 0.5f, 1.0f, 1.0f});
        for (uint32_t triangle = 0u; triangle < triangles; ++triangle)
            put(data, kTop + kListOffset + triangle * 2u, {0u, 3u, 6u, flags[triangle]});
        for (uint32_t vertex = 0u; vertex < 3u; ++vertex)
        {
            putFloats(data, 40u + vertex * 3u, {0.25f, 0.5f, 1.0f, 2.0f});
            const float shade = static_cast<float>(vertex * 100u);
            putFloats(data, 41u + vertex * 3u, {shade + 10.0f, 20.0f, 30.0f, 40.0f});
            putFloats(data, 42u + vertex * 3u, {1.5f, 2.0f, 3.0f, 255.0f});
        }
        return data;
    }

    VU1State stateAtTop()
    {
        VU1State state{};
        state.vf[0][3] = 1.0f;
        state.vi[1] = kTop;
        return state;
    }
}

void register_ps2_vu1_native_emit_tests()
{
    MiniTest::Case("PS2Vu1NativeEmit", [](TestCase &tc)
    {
        tc.Run("a visible triangle is packed into the free buffer and kicked", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            std::vector<uint8_t> data = batchOf({3u});
            RecordingKicker kicker;
            vu1native::emitTriangles(state, data.data(), kDataBytes, kicker);
            t.IsTrue(kicker.kicks.size() == 1u && kicker.kicks[0][0] == 300u && kicker.kicks[0][1] == 160u,
                     "one packet of ten quadwords from the second buffer");
            t.IsTrue(get(data, 300u)[0] == 0x8003u, "three vertices, end of packet");
            t.IsTrue(get(data, 302u) == Words{10u, 10u, 30u, 40u}, "colour scaled then truncated");
            t.IsTrue(get(data, 305u)[0] == 110u && get(data, 308u)[0] == 210u, "each corner keeps its colour");
            t.IsTrue(get(data, 303u) == Words{24u, 32u, 48u, 4080u}, "position in fixed point 4");
            t.IsTrue(get(data, 329u)[0] == 300u && get(data, 329u)[1] == 290u, "buffers swapped");
        });

        tc.Run("only back facing triangles are dropped", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            // The second flag test reads the stale register, so bit 1 is moot.
            std::vector<uint8_t> data = batchOf({2u, 1u, 3u});
            RecordingKicker kicker;
            vu1native::emitTriangles(state, data.data(), kDataBytes, kicker);
            t.IsTrue(kicker.kicks.size() == 2u, "the second and the third");
            t.IsTrue(state.vi[13] == 0 && state.vi[4] == static_cast<int32_t>(kTop) + kListOffset + 6,
                     "list walked to the end");
        });

        tc.Run("unexpected packets stay on the compiled path", [](TestCase &t)
        {
            const VU1State state = stateAtTop();
            std::vector<uint8_t> data = batchOf({3u});
            t.IsTrue(vu1native::emitCycles(state, data.data(), kDataBytes).has_value(), "normal batch");
            put(data, kTop + 1u, {0u, 0x20000000u, 0x12u, 0u});
            t.IsTrue(!vu1native::emitCycles(state, data.data(), kDataBytes), "two registers per vertex");
        });
    });
}
