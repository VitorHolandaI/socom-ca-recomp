#include "MiniTest.h"
#include "runtime/ps2_vu1_fmac_lanes.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <random>
#include <string>

namespace
{
    using LaneWords = std::array<uint32_t, 4>;

    // Bit patterns crowded around the limits the lane tests compare against.
    uint32_t edgeBiasedBits(std::mt19937 &rng)
    {
        constexpr uint32_t edges[] = {0x00000000u, 0x00800000u, 0x01FFFFFFu, 0x02000000u,
                                      0x7E000000u, 0x7F000000u, 0x7F7FFFFFu, 0x7F800000u};
        const uint32_t sign = (rng() & 1u) << 31;
        if (rng() % 3u == 0u)
            return sign | (rng() & 0x7FFFFFFFu);
        const uint32_t edge = edges[rng() % (sizeof(edges) / sizeof(edges[0]))];
        const int32_t nudge = static_cast<int32_t>(rng() % 5u) - 2;
        return sign | ((edge + static_cast<uint32_t>(nudge)) & 0x7FFFFFFFu);
    }

    LaneWords edgeBiasedLanes(std::mt19937 &rng)
    {
        return {edgeBiasedBits(rng), edgeBiasedBits(rng), edgeBiasedBits(rng), edgeBiasedBits(rng)};
    }

    __m128 toVector(const LaneWords &words)
    {
        return _mm_castsi128_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(words.data())));
    }

    LaneWords toWords(__m128 value)
    {
        LaneWords words{};
        _mm_storeu_si128(reinterpret_cast<__m128i *>(words.data()), _mm_castps_si128(value));
        return words;
    }

    // VU1Interpreter::normalizeOperand, on the raw bits.
    uint32_t scalarNormalizedBits(uint32_t bits)
    {
        const uint32_t exponent = (bits >> 23) & 0xFFu;
        if (exponent == 0u)
            return bits & 0x80000000u;
        if (exponent == 0xFFu)
            return (bits & 0x80000000u) | 0x7F7FFFFFu;
        return bits;
    }

    // fmacSumKeepsRange of ps2_vu1_core.cpp, on the raw bits.
    bool scalarSumKeepsRange(uint32_t resultBits, uint32_t accBits)
    {
        const uint32_t resultMag = resultBits & 0x7FFFFFFFu;
        const uint32_t accMag = accBits & 0x7FFFFFFFu;
        if (resultMag < 0x02000000u || resultMag >= 0x7F000000u)
            return false;
        return accMag < 0x7E000000u &&
               (resultMag & 0x7F800000u) + (21u << 23) > (accMag & 0x7F800000u);
    }

    template <class LaneTest>
    uint32_t lanesWhere(const LaneWords &words, LaneTest test)
    {
        uint32_t mask = 0u;
        for (uint32_t lane = 0u; lane < 4u; ++lane)
            mask |= test(words[lane], lane) ? (1u << lane) : 0u;
        return mask;
    }
}

void register_ps2_vu1_fmac_lanes_tests()
{
    MiniTest::Case("PS2VU1FmacLanes", [](TestCase &tc)
    {
        tc.Run("normalizeOperands matches the scalar operand rule on every lane", [](TestCase &t)
        {
            std::mt19937 rng(0x1A9E5u);
            size_t mismatches = 0u;
            for (size_t trial = 0u; trial < 200000u; ++trial)
            {
                const LaneWords in = edgeBiasedLanes(rng);
                const LaneWords out = toWords(vu1lanes::normalizeOperands(toVector(in)));
                for (uint32_t lane = 0u; lane < 4u; ++lane)
                    mismatches += out[lane] != scalarNormalizedBits(in[lane]) ? 1u : 0u;
            }
            t.Equals(mismatches, static_cast<size_t>(0u), "lanes equal the scalar rule");
        });

        tc.Run("singleOpLimitLanes flags only FLT_MIN and FLT_MAX magnitudes", [](TestCase &t)
        {
            std::mt19937 rng(0x51A61Eu);
            size_t mismatches = 0u;
            for (size_t trial = 0u; trial < 200000u; ++trial)
            {
                const LaneWords in = edgeBiasedLanes(rng);
                const uint32_t expected = lanesWhere(in, [](uint32_t bits, uint32_t)
                {
                    const uint32_t magnitude = bits & 0x7FFFFFFFu;
                    return magnitude == 0x00800000u || magnitude == 0x7F7FFFFFu;
                });
                mismatches += vu1lanes::singleOpLimitLanes(toVector(in)) != expected ? 1u : 0u;
            }
            t.Equals(mismatches, static_cast<size_t>(0u), "limit lanes equal the scalar test");
        });

        tc.Run("sumKeepsRangeLanes matches fmacSumKeepsRange on every lane", [](TestCase &t)
        {
            std::mt19937 rng(0x5A3EEu);
            size_t mismatches = 0u;
            size_t kept = 0u;
            for (size_t trial = 0u; trial < 400000u; ++trial)
            {
                const LaneWords result = edgeBiasedLanes(rng);
                LaneWords acc = edgeBiasedLanes(rng);
                if (trial % 2u == 0u) // exponents close enough to exercise the cancel margin
                    for (uint32_t lane = 0u; lane < 4u; ++lane)
                        acc[lane] = (result[lane] + ((rng() % 45u) << 23) - (22u << 23)) & 0x7FFFFFFFu;
                const uint32_t expected = lanesWhere(result, [&acc](uint32_t bits, uint32_t lane)
                { return scalarSumKeepsRange(bits, acc[lane]); });
                kept += expected != 0u ? 1u : 0u;
                mismatches += vu1lanes::sumKeepsRangeLanes(toVector(result), toVector(acc)) != expected ? 1u : 0u;
            }
            t.Equals(mismatches, static_cast<size_t>(0u), "kept lanes equal the scalar test");
            t.IsTrue(kept > 1000u, "the trials reach the keep branch");
        });

        tc.Run("singleResultIsNormal reports normal lanes and their signs", [](TestCase &t)
        {
            std::mt19937 rng(0x90A3A1u);
            size_t mismatches = 0u;
            for (size_t trial = 0u; trial < 200000u; ++trial)
            {
                const LaneWords in = edgeBiasedLanes(rng);
                const uint32_t lanes = rng() & 0xFu;
                const uint32_t normal = lanesWhere(in, [](uint32_t bits, uint32_t)
                {
                    const uint32_t magnitude = bits & 0x7FFFFFFFu;
                    return magnitude > 0x00800000u && magnitude < 0x7F7FFFFFu;
                });
                const uint32_t signs = lanesWhere(in, [](uint32_t bits, uint32_t) { return (bits >> 31) != 0u; });
                uint32_t negative = 0xFFFFFFFFu;
                const bool isNormal = vu1lanes::singleResultIsNormal(toVector(in), lanes, negative);
                if (isNormal != ((normal & lanes) == lanes) || negative != (signs & lanes))
                    ++mismatches;
            }
            t.Equals(mismatches, static_cast<size_t>(0u), "verdict and sign lanes equal the scalar test");
        });

        tc.Run("storeLanes writes the masked lanes and keeps the others", [](TestCase &t)
        {
            const LaneWords fresh = {0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u};
            for (uint32_t mask = 0u; mask < 16u; ++mask)
            {
                LaneWords target = {0xAAAAAAAAu, 0xBBBBBBBBu, 0xCCCCCCCCu, 0xDDDDDDDDu};
                const LaneWords before = target;
                float lanes[4];
                std::memcpy(lanes, target.data(), sizeof(lanes));
                vu1lanes::storeLanes(lanes, toVector(fresh), mask);
                std::memcpy(target.data(), lanes, sizeof(lanes));
                for (uint32_t lane = 0u; lane < 4u; ++lane)
                    t.Equals(target[lane], (mask >> lane) & 1u ? fresh[lane] : before[lane],
                             "mask=" + std::to_string(mask) + " lane=" + std::to_string(lane));
            }
        });

        tc.Run("macSignBits puts lane x in MAC bit 7", [](TestCase &t)
        {
            t.Equals(vu1lanes::macSignBits(0x1u), 0x80u, "x");
            t.Equals(vu1lanes::macSignBits(0x2u), 0x40u, "y");
            t.Equals(vu1lanes::macSignBits(0x4u), 0x20u, "z");
            t.Equals(vu1lanes::macSignBits(0x8u), 0x10u, "w");
            t.Equals(vu1lanes::macSignBits(0xFu), 0xF0u, "all");
        });
    });
}
