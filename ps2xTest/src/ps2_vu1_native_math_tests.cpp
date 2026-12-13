#include "MiniTest.h"
#include "vu/ps2_vu1_native_math.h"

#include <array>
#include <cfenv>
#include <cstring>

namespace
{
    // Zero, denormal, smallest and largest normals, infinity, NaN, ordinary.
    constexpr uint32_t kSpecialBits[] = {
        0x00000000u, 0x00000001u, 0x007FFFFFu, 0x00800000u, 0x00800001u, 0x01000000u,
        0x1F800000u, 0x20000000u, 0x3F800000u, 0x3FC00000u, 0x40490FDBu, 0x5F800000u,
        0x7E967699u, 0x7F000000u, 0x7F7FFFFFu, 0x7F800000u, 0x7FC00000u};

    float special(uint32_t index, bool negative)
    {
        const uint32_t bits = kSpecialBits[index % std::size(kSpecialBits)] | (negative ? 0x80000000u : 0u);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    using Bits = std::array<uint32_t, 4>;

    Bits bitsOf(__m128 value)
    {
        Bits out{};
        std::memcpy(out.data(), &value, sizeof(out));
        return out;
    }

    // The long form every native command used before the flush mode.
    Bits slowProduct(const float *s, float t)
    {
        return bitsOf(vu1lanes::normalizeOperands(
            _mm_mul_ps(vu1lanes::loadNormalized(s), vu1lanes::splatNormalized(t))));
    }

    Bits slowSum(const float *s, float t)
    {
        return bitsOf(vu1lanes::normalizeOperands(
            _mm_add_ps(vu1lanes::loadNormalized(s), vu1lanes::splatNormalized(t))));
    }
}

void register_ps2_vu1_native_math_tests()
{
    MiniTest::Case("PS2Vu1NativeMath", [](TestCase &tc)
    {
        tc.Run("flush mode gives the same bits as normalizing both ends", [](TestCase &t)
        {
            namespace math = vu1native::math;
            const int previous = std::fegetround();
            t.IsTrue(std::fesetround(FE_TOWARDZERO) == 0, "rounding mode");
            uint32_t wrong = 0u;
            const uint32_t count = static_cast<uint32_t>(std::size(kSpecialBits)) * 2u;
            for (uint32_t a = 0u; a < count; ++a)
                for (uint32_t b = 0u; b < count; ++b)
                {
                    const float s[4] = {special(a / 2u, a & 1u), special(a / 2u + 1u, a & 1u),
                                        special(a / 2u + 5u, false), special(a / 2u + 9u, true)};
                    const float factor = special(b / 2u, b & 1u);
                    const Bits product = slowProduct(s, factor), sum = slowSum(s, factor);
                    const math::FlushingDenormals flush;
                    wrong += bitsOf(math::product(s, vu1lanes::splatNormalized(factor))) != product;
                    wrong += bitsOf(math::sum(s, vu1lanes::splatNormalized(factor))) != sum;
                }
            std::fesetround(previous);
            t.IsTrue(wrong == 0u, "every special value pair matches");
        });

        tc.Run("the mode ends with its scope", [](TestCase &t)
        {
            const uint32_t before = _mm_getcsr();
            {
                const vu1native::math::FlushingDenormals flush;
                t.IsTrue((_mm_getcsr() & 0x8040u) == 0x8040u, "flush and denormals-are-zero");
            }
            t.IsTrue(_mm_getcsr() == before, "restored");
        });
    });
}
