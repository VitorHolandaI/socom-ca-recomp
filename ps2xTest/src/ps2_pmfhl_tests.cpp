#include "MiniTest.h"
#include "ps2_runtime_macros.h"

#include <array>

namespace
{
    // The macros take ctx->hi and ctx->lo, so the second pipeline is hi1/lo1.
    struct MultiplyRegisters
    {
        uint64_t hi = 0u;
        uint64_t lo = 0u;
        uint64_t hi1 = 0u;
        uint64_t lo1 = 0u;
    };

    // What MULTU leaves behind: two sign-extended 32-bit halves.
    uint64_t signExtendWord(uint64_t word)
    {
        return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(word)));
    }

    std::array<uint32_t, 4> words(__m128i value)
    {
        std::array<uint32_t, 4> out{};
        _mm_storeu_si128(reinterpret_cast<__m128i *>(out.data()), value);
        return out;
    }

    __m128i halfwords(const std::array<int16_t, 8> &value)
    {
        return _mm_loadu_si128(reinterpret_cast<const __m128i *>(value.data()));
    }

    // rs[i] * rt[i] = 10, 40, 90, 160, 250, 360, 490, 640
    R5900Context contextWithOperands()
    {
        R5900Context ctx{};
        ctx.r[4] = halfwords({1, 2, 3, 4, 5, 6, 7, 8});
        ctx.r[5] = halfwords({10, 20, 30, 40, 50, 60, 70, 80});
        return ctx;
    }

    uint64_t joinWords(uint32_t low, uint32_t high)
    {
        return (static_cast<uint64_t>(high) << 32) | low;
    }

    uint64_t lowDoubleword(__m128i value)
    {
        return static_cast<uint64_t>(_mm_cvtsi128_si64(value));
    }
}

void register_ps2_pmfhl_tests()
{
    MiniTest::Case("PS2Pmfhl", [](TestCase &tc)
    {
        tc.Run("lw joins HI and LO into the 64-bit product", [](TestCase &t)
        {
            const uint64_t product = 0x89ABCDEFull * 0x76543210ull;
            MultiplyRegisters r;
            r.lo = signExtendWord(product);
            r.hi = signExtendWord(product >> 32);
            t.IsTrue(lowDoubleword(PS2_PMFHL_LW(r.hi, r.lo)) == product, "HI is the upper word");
        });

        tc.Run("lw takes the upper half from the second pipeline", [](TestCase &t)
        {
            MultiplyRegisters r;
            r.lo1 = 80u; // __muldi3 reads MULTU1(8, 10) through PCPYUD
            const __m128i value = PS2_PMFHL_LW(r.hi, r.lo);
            t.IsTrue(lowDoubleword(_mm_unpackhi_epi64(value, value)) == 80u, "LO1 and HI1");
        });

        tc.Run("uw takes the upper word of each register", [](TestCase &t)
        {
            const MultiplyRegisters r{0x2222222233333333ull, 0x1111111144444444ull,
                                      0x6666666677777777ull, 0x5555555588888888ull};
            t.IsTrue(words(PS2_PMFHL_UW(r.hi, r.lo)) ==
                         std::array<uint32_t, 4>{0x11111111u, 0x22222222u, 0x55555555u, 0x66666666u},
                     "LO.w1 HI.w1 LO.w3 HI.w3");
        });

        tc.Run("slw saturates each HI:LO pair to 32 bits", [](TestCase &t)
        {
            MultiplyRegisters r;
            r.hi = 1u;           // 0x1_00000000: above INT32_MAX
            r.hi1 = 0xFFFFFFFFu; // -5 across HI1:LO1
            r.lo1 = 0xFFFFFFFBu;
            t.IsTrue(words(PS2_PMFHL_SLW(r.hi, r.lo)) ==
                         std::array<uint32_t, 4>{0x7FFFFFFFu, 0u, 0xFFFFFFFBu, 0xFFFFFFFFu},
                     "clamped, then sign-extended");
        });

        tc.Run("lh keeps the low halfword of each word", [](TestCase &t)
        {
            const MultiplyRegisters r{0x0000F0030000F002ull, 0x0001000100008000ull,
                                      0x0000000700000006ull, 0x0000000500000004ull};
            t.IsTrue(words(PS2_PMFHL_LH(r.hi, r.lo)) ==
                         std::array<uint32_t, 4>{0x00018000u, 0xF003F002u, 0x00050004u, 0x00070006u},
                     "LO, HI, LO1, HI1 without saturation");
        });

        tc.Run("sh saturates each word to a halfword", [](TestCase &t)
        {
            const MultiplyRegisters r{0x00000002FFFF0000ull, 0x0000000100010000ull,
                                      0x0000000700000006ull, 0x0000000500000004ull};
            t.IsTrue(words(PS2_PMFHL_SH(r.hi, r.lo)) ==
                         std::array<uint32_t, 4>{0x00017FFFu, 0x00028000u, 0x00050004u, 0x00070006u},
                     "LO, HI, LO1, HI1 clamped");
        });

        tc.Run("pmulth keeps eight separate products", [](TestCase &t)
        {
            R5900Context ctx = contextWithOperands();
            R5900Context *guest = &ctx;
            PS2_PMULTH(guest, 6, 4, 5);
            t.IsTrue(words(ctx.r[6]) == std::array<uint32_t, 4>{10u, 90u, 250u, 490u}, "rd: even products");
            t.IsTrue(ctx.lo == joinWords(10u, 40u) && ctx.lo1 == joinWords(250u, 360u), "LO, LO1");
            t.IsTrue(ctx.hi == joinWords(90u, 160u) && ctx.hi1 == joinWords(490u, 640u), "HI, HI1");
        });

        tc.Run("phmadh adds neighbours without accumulating", [](TestCase &t)
        {
            R5900Context ctx = contextWithOperands();
            ctx.lo = 1234u; // whatever was there must not be added
            R5900Context *guest = &ctx;
            PS2_PHMADH(guest, 6, 4, 5);
            t.IsTrue(words(ctx.r[6]) == std::array<uint32_t, 4>{50u, 250u, 610u, 1130u}, "rd: pair sums");
            t.IsTrue(ctx.lo == joinWords(50u, 40u) && ctx.lo1 == joinWords(610u, 360u), "LO, LO1");
            t.IsTrue(ctx.hi == joinWords(250u, 160u) && ctx.hi1 == joinWords(1130u, 640u), "HI, HI1");
        });
    });
}
