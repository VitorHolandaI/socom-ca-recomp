#include "MiniTest.h"
#include "runtime/ps2_vu1_native.h"

#include <array>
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

    void putWords(std::vector<uint8_t> &data, uint32_t qword, const std::array<uint32_t, 4> &words)
    {
        std::memcpy(data.data() + qword * 16u, words.data(), 16u);
    }

    // A PACKED GIF packet of one register: tag plus one qword.
    void putStatePacket(std::vector<uint8_t> &data, uint32_t qword)
    {
        putWords(data, qword, {0x8001u, 0x10000000u, 0xEu, 0u});
    }

    class PassKicker final : public vu1native::PacketKicker
    {
    public:
        void kick(uint32_t qword, uint32_t bytes) override { kicks.push_back({qword, bytes}); }
        std::vector<std::array<uint32_t, 2>> kicks;
    };

    // Two vertices at (1,0,0): the first faces the light, the second away.
    std::vector<uint8_t> detailBatch()
    {
        std::vector<uint8_t> data(kDataBytes, 0u);
        putWords(data, kTop + 2u, {0u, 0u, 2u, 0u});
        put(data, 340u, {1.0f, 2.0f, 0.0f, 0.0f});  // eye
        putWords(data, 340u, {0x3F800000u, 0x40000000u, 0u, 9u});
        put(data, 341u, {0.0f, -1.0f, 0.0f, 0.5f}); // light, base alpha
        put(data, 342u, {1.0f, 0.0f, 0.0f, 0.0f});  // texture matrix
        put(data, 343u, {0.0f, 1.0f, 0.0f, 2.0f});
        put(data, 344u, {0.0f, 0.0f, 1.0f, 100.0f});
        put(data, 345u, {10.0f, 20.0f, 0.0f, 0.125f});
        putStatePacket(data, 346u);
        for (uint32_t vertex = 0u; vertex < 2u; ++vertex)
        {
            const float ny = vertex == 0u ? 1.0f : -1.0f;
            put(data, kTop + 4u + vertex * 3u, {1.0f, 0.0f, 0.0f, 0.0f});
            put(data, kTop + 5u + vertex * 3u, {0.0f, 0.0f, ny, 0.0f});
            put(data, kTop + 6u + vertex * 3u, {1.0f, 2.0f, 3.0f, 0.0f});
            put(data, 41u + vertex * 3u, {7.0f, 8.0f, 9.0f, 99.0f});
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

void register_ps2_vu1_native_pass_tests()
{
    MiniTest::Case("PS2Vu1NativePass", [](TestCase &tc)
    {
        tc.Run("command 58 writes the detail coordinate and its fade", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            state.vf[4][3] = 2.0f; // every vertex projects with w = 2
            std::vector<uint8_t> data = detailBatch();
            PassKicker kicker;
            t.IsTrue(vu1native::detailCycles(state, data.data(), kDataBytes).has_value(), "accepted");
            vu1native::detailPass(state, data.data(), kDataBytes, kicker);
            t.IsTrue(get(data, 40u)[0] == 5.5f && get(data, 40u)[1] == 10.0f, "matrix over w");
            t.IsTrue(get(data, 41u) == Qword{7.0f, 8.0f, 9.0f, 3.0f}, "only alpha: 0.5 * 12 * 0.5");
            t.IsTrue(get(data, 44u)[3] == 0.0f, "facing away from the light");
            t.IsTrue(kicker.kicks.size() == 1u && kicker.kicks[0][0] == 346u && kicker.kicks[0][1] == 32u,
                     "state packet");
            t.IsTrue(state.vi[14] == 9 && state.vi[6] == 634, "next record and the return to command 38");
        });

        tc.Run("command 46 scales the coordinates once per pass", [](TestCase &t)
        {
            VU1State state = stateAtTop();
            state.vi[14] = 9;
            std::vector<uint8_t> data(kDataBytes, 0u);
            putWords(data, kTop + 2u, {0u, 0u, 2u, 0u});
            putWords(data, 348u, {0u, 0u, 1u, 0u}); // one pass
            putStatePacket(data, 349u);
            put(data, 357u, {3.0f, 0.0f, 0.0f, 0.0f});
            put(data, 40u, {1.0f, 2.0f, 5.0f, 6.0f});
            put(data, 43u, {4.0f, 8.0f, 5.0f, 6.0f});
            PassKicker kicker;
            t.IsTrue(vu1native::scrollCycles(state, data.data(), kDataBytes).has_value(), "accepted");
            vu1native::scrollPass(state, data.data(), kDataBytes, kicker);
            t.IsTrue(get(data, 40u) == Qword{3.0f, 6.0f, 5.0f, 6.0f} && get(data, 43u)[0] == 12.0f, "xy only");
            t.IsTrue(kicker.kicks.size() == 1u && kicker.kicks[0][0] == 349u, "state packet");
            t.IsTrue(state.vi[14] == 18, "next record");
        });
    });
}
