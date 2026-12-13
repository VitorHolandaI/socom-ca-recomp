#include "MiniTest.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu0_native.h"
#include "runtime/ps2_vu_rounding.h"

#include <cstdint>
#include <cstring>
#include <random>
#include <string>

namespace
{
    constexpr uint32_t kNopLower = 0x8000033Cu;
    constexpr uint32_t kEndBit = 0x40000000u;

    // The interpreter running the same four instructions is the reference.
    struct TransformFixture
    {
        PS2Memory mem;
        GS gs;
        VU1Interpreter reference;

        bool initialize()
        {
            if (!mem.initialize())
                return false;
            gs.init(mem.getGSVRAM(), static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &mem.gs());
            const uint32_t pairs[] = {kNopLower, 0x01C821BCu, kNopLower, 0x01C828BDu,
                                      kNopLower, 0x01C830BEu | kEndBit, kNopLower, 0x01C03A4Bu};
            std::memset(mem.getVU1Code(), 0, PS2_VU1_CODE_SIZE);
            std::memcpy(mem.getVU1Code(), pairs, sizeof(pairs));
            mem.markVU1CodeModified();
            return true;
        }

        void run(const VU1State &input)
        {
            reference.reset();
            reference.state() = input;
            reference.execute(mem.getVU1Code(), PS2_VU1_CODE_SIZE, mem.getVU1Data(), PS2_VU1_DATA_SIZE,
                              gs, &mem, 0u, 0u, 0u, 64u);
        }
    };

    float randomLane(std::mt19937 &rng)
    {
        // Mostly ordinary values, sometimes the raw bit patterns at the limits.
        uint32_t bits = rng();
        if (rng() % 4u != 0u)
            return static_cast<float>(static_cast<int32_t>(bits % 200001u) - 100000) / 37.0f;
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    VU1State randomState(std::mt19937 &rng)
    {
        VU1State state{};
        for (uint32_t reg = 4u; reg <= 9u; ++reg)
            for (float &lane : state.vf[reg])
                lane = randomLane(rng);
        for (float &lane : state.acc)
            lane = randomLane(rng);
        state.vf[0][3] = 1.0f;
        state.status = rng() & 0xFC0u;
        state.mac = rng() & 0xFFFFu;
        return state;
    }

    bool sameResult(const VU1State &a, const VU1State &b)
    {
        return std::memcmp(a.vf, b.vf, sizeof(a.vf)) == 0 && std::memcmp(a.acc, b.acc, sizeof(a.acc)) == 0 &&
               a.mac == b.mac && a.status == b.status;
    }
}

void register_ps2_vu0_native_tests()
{
    MiniTest::Case("PS2VU0Native", [](TestCase &tc)
    {
        tc.Run("VU rounding truncates SSE and x87 inside its scope only", [](TestCase &t)
        {
            volatile float one = 1.0f, three = 3.0f;
            // 1/5, not 1/3: with 64 mantissa bits 1/3 rounds the same in both modes.
            volatile long double wideOne = 1.0L, wideFive = 5.0L;
            const float nearest = one / three;
            const long double wideNearest = wideOne / wideFive;
            // volatile results: the divisions must finish inside the scope.
            volatile float truncated = 0.0f;
            volatile long double wideTruncated = 0.0L;
            {
                const VuRoundTowardZero rounding;
                truncated = one / three;
                wideTruncated = wideOne / wideFive;
            }
            const float after = one / three;
            const long double wideAfter = wideOne / wideFive;
            t.IsTrue(truncated < nearest, "SSE toward zero");
            t.IsTrue(wideTruncated < wideNearest, "x87 toward zero");
            t.IsTrue(after == nearest && wideAfter == wideNearest, "both restored");
        });

        tc.Run("restartCycles then execute matches a full reset", [](TestCase &t)
        {
            TransformFixture fx;
            t.IsTrue(fx.initialize(), "VU memory should initialize");
            std::mt19937 rng(0x7E5u);
            VU1Interpreter reused;
            for (uint32_t round = 0u; round < 200u; ++round)
            {
                const VU1State input = randomState(rng);
                reused.restartCycles();
                reused.state() = input;
                reused.execute(fx.mem.getVU1Code(), PS2_VU1_CODE_SIZE, fx.mem.getVU1Data(), PS2_VU1_DATA_SIZE,
                               fx.gs, &fx.mem, 0u, 0u, 0u, 64u);
                fx.run(input);
                if (!sameResult(reused.state(), fx.reference.state()))
                {
                    t.Fail("leftover state changed the result at round " + std::to_string(round));
                    break;
                }
            }
        });

        tc.Run("transformPoint matches the interpreter bit for bit", [](TestCase &t)
        {
            TransformFixture fx;
            t.IsTrue(fx.initialize(), "VU memory should initialize");
            std::mt19937 rng(0x50C0u);
            uint32_t handled = 0u;
            for (uint32_t round = 0u; round < 20000u; ++round)
            {
                const VU1State input = randomState(rng);
                VU1State native = input;
                if (!vu0native::transformPoint(native))
                {
                    t.IsTrue(sameResult(native, input), "a refused call must not change the state");
                    continue;
                }
                ++handled;
                fx.run(input);
                if (!sameResult(native, fx.reference.state()))
                {
                    t.Fail("result differs from the interpreter at round " + std::to_string(round));
                    break;
                }
            }
            t.IsTrue(handled > 10000u, "most calls should take the native path");
        });
    });
}
