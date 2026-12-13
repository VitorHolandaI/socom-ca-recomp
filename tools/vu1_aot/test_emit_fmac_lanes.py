import unittest

import emit_cpp
import emit_fmac_lanes
import generate
from test_generate import END_PAIR, NOP_PAIR, fake_blob


def plain_upper(op: int, dest: int = 0xF, ft: int = 7, fs: int = 6, fd: int = 5) -> int:
    return (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | op


def special_upper(sop: int, dest: int = 0xF, ft: int = 7, fs: int = 6) -> int:
    return (dest << 21) | (ft << 16) | (fs << 11) | ((sop >> 2) << 6) | 0x3C | (sop & 3)


def joined(lines: list[str]) -> str:
    return "\n".join(lines)


class FmacFormTest(unittest.TestCase):
    def test_decodes_kind_source_and_destination(self) -> None:
        cases = {
            plain_upper(0x03): ("add", "broadcast", 3, False),
            plain_upper(0x0A): ("muladd", "broadcast", 2, False),
            plain_upper(0x1C): ("mul", "q", 0, False),
            plain_upper(0x26): ("sub", "i", 0, False),
            plain_upper(0x2D): ("mulsub", "vector", 0, False),
            special_upper(0x09): ("muladd", "broadcast", 1, True),
            special_upper(0x18): ("mul", "broadcast", 0, True),
            special_upper(0x2A): ("mul", "vector", 0, True),
        }
        for upper, (kind, source, lane, to_acc) in cases.items():
            form = emit_fmac_lanes.decode_fmac_form(upper)
            self.assertIsNotNone(form, f"upper {upper:#010x}")
            self.assertEqual((form.kind, form.source, form.broadcast_lane, form.to_acc),
                             (kind, source, lane, to_acc), f"upper {upper:#010x}")

    def test_leaves_non_fmac_and_outer_products_to_the_scalar_emitter(self) -> None:
        for upper in (plain_upper(0x10), plain_upper(0x1D), plain_upper(0x2B), plain_upper(0x2F),
                      plain_upper(0x2E), special_upper(0x2E), special_upper(0x10),
                      special_upper(0x1D), special_upper(0x2F), plain_upper(0x00, dest=0)):
            self.assertIsNone(emit_fmac_lanes.try_emit_fmac_lanes(upper, True), f"upper {upper:#010x}")

    def test_dest_mask_becomes_component_order(self) -> None:
        self.assertEqual(emit_fmac_lanes.component_lanes(0b1000), 0b0001)
        self.assertEqual(emit_fmac_lanes.component_lanes(0b1110), 0b0111)
        self.assertEqual(emit_fmac_lanes.component_lanes(0b0001), 0b1000)


class UnreadFmacTest(unittest.TestCase):
    def test_single_operation_normalizes_and_stores_inline(self) -> None:
        pre, post, reads_q, writes_vf0 = emit_fmac_lanes.try_emit_fmac_lanes(plain_upper(0x28, dest=0xE), True)
        self.assertIn("_mm_add_ps(uS, uT)", joined(pre))
        self.assertNotIn("normalizeOperand(", joined(pre))
        text = joined(post)
        self.assertIn("aotSkipFlags && (vu1lanes::singleOpLimitLanes(uVec) & 0x7u) == 0u", text)
        self.assertIn("vu1lanes::storeLanes(s->m_state.vf[5], vu1lanes::normalizeOperands(uVec), 0x7u);", text)
        self.assertFalse(reads_q)
        self.assertFalse(writes_vf0)

    def test_product_sum_keeps_the_range_test_of_resolve_fmac_flags(self) -> None:
        pre, post, _, _ = emit_fmac_lanes.try_emit_fmac_lanes(plain_upper(0x0B, dest=0xF), True)
        self.assertIn("const __m128 uAccRaw = _mm_loadu_ps(s->m_state.acc);", pre)
        self.assertIn("_mm_add_ps(vu1lanes::normalizeOperands(uAccRaw), _mm_mul_ps(uS, uT))", joined(pre))
        text = joined(post)
        self.assertIn("(vu1lanes::sumKeepsRangeLanes(uVec, uAccRaw) & 0xFu) == 0xFu", text)
        self.assertIn("vu1lanes::storeLanes(s->m_state.vf[5], uVec, 0xFu);", text)

    def test_slow_path_is_the_scalar_call_with_the_unread_mark(self) -> None:
        upper = plain_upper(0x0B)
        _, post, _, _ = emit_fmac_lanes.try_emit_fmac_lanes(upper, True)
        text = joined(post)
        order = [text.index("s->m_flagsUnread = s->m_lazyFlags;"),
                 text.index(f"s->m_currentUpperInstruction = 0x{upper:08X}u;"),
                 text.index("_mm_storeu_ps(uRes, uVec);"),
                 text.index("s->applyFmacDest(s->m_state.vf[5], uRes, 15u);"),
                 text.index("s->m_flagsUnread = false;")]
        self.assertEqual(order, sorted(order))

    def test_accumulator_destination(self) -> None:
        _, post, _, _ = emit_fmac_lanes.try_emit_fmac_lanes(special_upper(0x09, dest=0xE), True)
        text = joined(post)
        self.assertIn("vu1lanes::storeLanes(s->m_state.acc, uVec, 0x7u);", text)
        self.assertIn("s->applyFmacDestAcc(uRes, 14u);", text)

    def test_vf0_destination_stores_nothing_inline(self) -> None:
        _, post, _, writes_vf0 = emit_fmac_lanes.try_emit_fmac_lanes(plain_upper(0x28, fd=0), True)
        self.assertNotIn("storeLanes", joined(post))
        self.assertIn("s->applyFmacDest(s->m_state.vf[0], uRes, 15u);", joined(post))
        self.assertTrue(writes_vf0)

    def test_q_and_i_operands(self) -> None:
        pre, _, reads_q, _ = emit_fmac_lanes.try_emit_fmac_lanes(plain_upper(0x1C), True)
        self.assertIn("const __m128 uT = vu1lanes::splatNormalized(s->m_state.q);", pre)
        self.assertTrue(reads_q)
        pre, _, reads_q, _ = emit_fmac_lanes.try_emit_fmac_lanes(plain_upper(0x1E), True)
        self.assertIn("const __m128 uT = vu1lanes::splatNormalized(s->m_state.i);", pre)
        self.assertFalse(reads_q)


class ReadFmacTest(unittest.TestCase):
    def test_single_operation_queues_the_sign_flags_inline(self) -> None:
        _, post, _, _ = emit_fmac_lanes.try_emit_fmac_lanes(plain_upper(0x2A, dest=0xE), False)
        text = joined(post)
        self.assertIn("s->m_simdFlags && vu1lanes::singleResultIsNormal(uVec, 0x7u, uNegative)", text)
        self.assertIn("s->queueFmacFlags(vu1lanes::macSignBits(uNegative), uNegative != 0u ? 0x2u : 0u, 0u);", text)
        self.assertIn("vu1lanes::storeLanes(s->m_state.vf[5], uVec, 0x7u);", text)
        self.assertNotIn("m_flagsUnread", text)
        self.assertNotIn("aotSkipFlags", text)

    def test_product_sum_always_takes_the_scalar_call(self) -> None:
        _, post, _, _ = emit_fmac_lanes.try_emit_fmac_lanes(plain_upper(0x0B), False)
        text = joined(post)
        self.assertNotIn("queueFmacFlags", text)
        self.assertIn("s->applyFmacDest(s->m_state.vf[5], uRes, 15u);", text)


class ScalarAgreementTest(unittest.TestCase):
    def test_reported_dependencies_match_the_scalar_emitter(self) -> None:
        uppers = [plain_upper(op, fd=fd) for op in range(0x30) for fd in (0, 5)]
        uppers += [special_upper(sop) for sop in range(0x30)]
        checked = 0
        for upper in uppers:
            lanes = emit_fmac_lanes.try_emit_fmac_lanes(upper, True)
            if lanes is None:
                continue
            scalar = emit_cpp.try_emit_upper(upper)
            self.assertIsNotNone(scalar, f"upper {upper:#010x}")
            self.assertEqual(lanes[2:], scalar[2:], f"upper {upper:#010x}")
            self.assertIn("applyFmacDest", joined(scalar[1]), f"upper {upper:#010x}")
            checked += 1
        self.assertGreater(checked, 50)


class RenderOptionTest(unittest.TestCase):
    def test_reference_output_has_no_lane_code(self) -> None:
        code = fake_blob({0: (generate.NOP_LOWER, plain_upper(0x28)), 8: NOP_PAIR, 16: END_PAIR, 24: NOP_PAIR})
        reference = generate.render(code, [0])
        self.assertNotIn("vu1lanes::", reference)
        self.assertNotIn("aotSkipFlags", reference)

    def test_option_declares_the_skip_condition_once_per_block(self) -> None:
        code = fake_blob({0: (generate.NOP_LOWER, plain_upper(0x28)), 8: NOP_PAIR, 16: END_PAIR, 24: NOP_PAIR})
        out = generate.render(code, [0], fmac_lanes=True)
        self.assertIn("vu1lanes::", out)
        self.assertEqual(out.count("const bool aotSkipFlags = s->m_lazyFlags && s->m_skipUnreadFlags;"),
                         out.count("auto bb_"))
        self.assertLess(out.index("const bool aotSkipFlags"), out.index("L_start:"))

    def test_untranslated_upper_is_reported_with_its_address(self) -> None:
        clip = special_upper(0x1F)
        with self.assertRaisesRegex(ValueError, f"0x{clip:08X} em 0x0040"):
            generate._emit_upper(clip, 0x40, set(), True)


if __name__ == "__main__":
    unittest.main()
