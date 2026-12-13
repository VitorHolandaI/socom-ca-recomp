#include "MiniTest.h"
#include "runtime/ps2_vu1_native.h"

#include <array>
#include <cstring>
#include <vector>

namespace
{
    using Qword = std::array<float, 4>;
    constexpr uint32_t kDataBytes = 0x4000u, kTop = 512u, kClipped = 700u;

    void put(std::vector<uint8_t> &data, uint32_t at, const Qword &value)
    {
        std::memcpy(data.data() + at * 16u, value.data(), 16u);
    }

    Qword get(const std::vector<uint8_t> &data, uint32_t at)
    {
        Qword value{};
        std::memcpy(value.data(), data.data() + at * 16u, 16u);
        return value;
    }

    // Identity rows with w = 2, so every position is halved on output.
    VU1State clippedState(int32_t vertices)
    {
        VU1State state{};
        state.vf[0][3] = 1.0f;
        state.vf[1][0] = 1.0f;
        state.vf[2][1] = 1.0f;
        state.vf[3][2] = 1.0f;
        state.vf[4][3] = 2.0f;
        state.vi[1] = kTop;
        state.vi[8] = kClipped;
        state.vi[10] = vertices;
        return state;
    }

    std::vector<uint8_t> clippedData()
    {
        std::vector<uint8_t> data(kDataBytes, 0u);
        put(data, 38u, {2.0f, 2.0f, 2.0f, 1.0f});
        put(data, kClipped, {4.0f, 6.0f, 8.0f, 0.0f});
        put(data, kClipped + 1u, {1.0f, 3.0f, 0.0f, 0.0f});
        put(data, kClipped + 2u, {10.0f, 20.0f, 30.0f, 40.0f});
        return data;
    }
}

void register_ps2_vu1_native_stream_tests()
{
    MiniTest::Case("PS2Vu1NativeStream", [](TestCase &tc)
    {
        tc.Run("command 12 transforms the clipper's vertices into 150", [](TestCase &t)
        {
            const vu1native::StreamCommand *command = vu1native::findStreamCommand(0x0A90u);
            t.IsTrue(command != nullptr && command->kickQword == 423, "kicks 423 first");
            VU1State state = clippedState(1);
            std::vector<uint8_t> data = clippedData();
            vu1native::runStream(*command, state, data.data(), kDataBytes);
            t.IsTrue(get(data, 152u) == Qword{2.0f, 3.0f, 4.0f, 255.0f}, "position");
            t.IsTrue(state.vi[9] == 0 && state.vi[4] == 153, "count and output cursor");
        });

        tc.Run("command 16 takes its count from the header list", [](TestCase &t)
        {
            const vu1native::StreamCommand *command = vu1native::findStreamCommand(0x0AE8u);
            VU1State state = clippedState(0);
            std::vector<uint8_t> data = clippedData();
            const int32_t count = 0x8000 + 3;
            std::memcpy(data.data() + (kTop + 1u) * 16u, &count, sizeof(count));
            const auto pairs = vu1native::streamCycles(*command, state, data.data(), kDataBytes);
            t.IsTrue(pairs.has_value(), "three vertices fit");
            vu1native::runStream(*command, state, data.data(), kDataBytes);
            t.IsTrue(state.vi[10] == static_cast<int16_t>(0x8003) && state.vi[6] == 423, "guest registers");
        });

        tc.Run("an empty stream stays on the compiled path", [](TestCase &t)
        {
            const vu1native::StreamCommand *command = vu1native::findStreamCommand(0x0CA8u);
            VU1State state = clippedState(0);
            std::vector<uint8_t> data = clippedData();
            t.IsTrue(!vu1native::streamCycles(*command, state, data.data(), kDataBytes), "no vertices");
        });

        tc.Run("every stream entry is a native entry", [](TestCase &t)
        {
            for (const uint32_t pc : {0x0A90u, 0x0AC8u, 0x0AE8u, 0x0CA8u, 0x0CC8u, 0x0CE8u,
                                      0x1110u, 0x1138u, 0x1160u, 0x1278u, 0x13C0u})
                t.IsTrue(vu1native::isNativeEntry(pc), "native entry");
            t.IsTrue(vu1native::findStreamCommand(0x1F30u) == nullptr, "the clipper is not a stream");
        });
    });
}
