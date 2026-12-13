import unittest

import rewrite_parallel_multiply

GENERATED = """    // 0x672acc: 0x718c5f09  pmulth      $t3, $t4, $t4
    ctx->pc = 0x672accu;
    { __m128i prod = _mm_madd_epi16(GPR_VEC(ctx, 12), GPR_VEC(ctx, 12)); 
   ctx->lo = (uint32_t)result; ctx->hi = (uint32_t)(result >> 32); 
   SET_GPR_U64(ctx, 11, result); }
label_672ad0:
    // 0x672af0: 0x71474449  phmadh      $t0, $t2, $a3
    ctx->pc = 0x672af0u;
    { __m128i evens = _mm_shuffle_epi32(GPR_VEC(ctx, 10), _MM_SHUFFLE(2,0,2,0)); 
   SET_GPR_U64(ctx, 8, acc); }
label_672af4:
"""


class RewriteParallelMultiplyTest(unittest.TestCase):
    def test_each_block_becomes_the_runtime_macro(self) -> None:
        out = rewrite_parallel_multiply.rewrite_source(GENERATED)
        self.assertIn("    ctx->pc = 0x672accu;\n    PS2_PMULTH(ctx, 11, 12, 12);\nlabel_672ad0:\n", out)
        self.assertIn("    ctx->pc = 0x672af0u;\n    PS2_PHMADH(ctx, 8, 10, 7);\nlabel_672af4:\n", out)
        self.assertNotIn("_mm_madd_epi16", out)

    def test_an_unrecognised_shape_is_refused(self) -> None:
        broken = GENERATED.replace("SET_GPR_U64(ctx, 8, acc); }", "SET_GPR_U32(ctx, 8, acc); }")
        with self.assertRaisesRegex(ValueError, "1 de 2"):
            rewrite_parallel_multiply.rewrite_source(broken)


if __name__ == "__main__":
    unittest.main()
