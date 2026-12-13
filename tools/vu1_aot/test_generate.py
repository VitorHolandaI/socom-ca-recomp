import os
import struct
import tempfile
import unittest
from pathlib import Path

import emit_cpp
import generate


def fake_blob(pairs: dict[int, tuple[int, int]]) -> bytes:
    code = bytearray(generate.CODE_SIZE)
    for pc, words in pairs.items():
        struct.pack_into("<II", code, pc, *words)
    return bytes(code)


class ReachablePairsTest(unittest.TestCase):
    def test_stops_after_the_e_bit_delay_slot(self) -> None:
        code = fake_blob({8: (0, generate.E_BIT)})
        self.assertEqual(generate.reachable_pairs(code, [0]), [0, 8, 16])

    def test_follows_bal_target_and_jr_back_to_the_link(self) -> None:
        bal = (generate.JUMP_LINK << 25) | 7  # target 64, links 16
        jr = 0x24 << 25
        code = fake_blob({0: (bal, 0), 16: (0, generate.E_BIT), 64: (jr, 0)})
        reached = generate.reachable_pairs(code, [0])
        self.assertIn(64, reached)
        self.assertIn(24, reached)

    def test_follows_jr_jump_table_entries(self) -> None:
        jr = 0x24 << 25
        nop = generate.NOP_LOWER
        # 0x00: JR; 0x08: NOP; 0x10: B 0x80 (off=(0x80-0x18)/8 = 13); 0x18: NOP
        b_to_80 = (0x20 << 25) | 13
        code = fake_blob({
            0x00: (jr, 0),
            0x08: (nop, 0),
            0x10: (b_to_80, 0),
            0x18: (nop, 0),
            0x80: (nop, generate.E_BIT),
            0x88: (nop, 0),
        })
        reached = generate.reachable_pairs(code, [0])
        self.assertIn(0x80, reached)
        self.assertIn(0x88, reached)

    def test_unconditional_branch_does_not_fall_through(self) -> None:
        branch = (0x20 << 25) | 7  # target 64
        code = fake_blob({0: (branch, 0), 64: (0, generate.E_BIT)})
        self.assertEqual(generate.reachable_pairs(code, [0]), [0, 8, 64, 72])

    def test_render_is_deterministic_and_carries_the_hash(self) -> None:
        code = fake_blob({0: (generate.NOP_LOWER, 0x000002FF), 8: (generate.NOP_LOWER, generate.E_BIT | 0x2FF)})
        first = generate.render(code, [0])
        self.assertEqual(first, generate.render(code, [0]))
        self.assertIn(f"0x{generate.code_hash(code):016X}ull", first)
        self.assertIn("bb_0000", first)
        self.assertNotIn("switch (m_state.pc)", first)

    def test_unliftable_pair_stays_in_the_block_only_when_asked(self) -> None:
        fmand = (0x1A << 25) | (1 << 16)
        nop = (generate.NOP_LOWER, 0x000002FF)
        code = fake_blob({0: nop, 8: (fmand, 0x000002FF), 16: nop,
                          24: (generate.NOP_LOWER, generate.E_BIT | 0x2FF), 32: nop})
        reference = generate.render(code, [0])
        self.assertNotIn("stepPair", reference)
        mixed = generate.render(code, [0], interpret_unliftable=True)
        self.assertEqual(mixed.count("s->stepPair("), 1)
        self.assertIn("getDecodedInstructionPairForPc(context.vuCode", mixed)
        self.assertEqual(mixed.count("++s->m_cycle; ++ran;"), reference.count("++s->m_cycle; ++ran;") + 1)

    def test_a_pending_p_keeps_the_block_only_when_asked(self) -> None:
        fmand = (0x1A << 25) | (1 << 16)
        nop = (generate.NOP_LOWER, 0x000002FF)
        code = fake_blob({0: nop, 8: (fmand, 0x000002FF), 16: nop,
                          24: (generate.NOP_LOWER, generate.E_BIT | 0x2FF), 32: nop})
        reference = generate.render(code, [0], interpret_unliftable=True)
        self.assertIn("m_efu[0].valid || m_efu[1].valid ||", reference)
        self.assertIn("!s->compiledStateReady()", reference)
        self.assertNotIn("compiledStateReadyBesidesP", reference)
        kept = generate.render(code, [0], interpret_unliftable=True, pending_p_blocks=True)
        # Two results in flight could commit out of order: that stays exact.
        self.assertIn("(m_efu[0].valid && m_efu[1].valid) ||", kept)
        self.assertNotIn("m_efu[0].valid || m_efu[1].valid", kept)
        self.assertIn("!s->compiledStateReadyBesidesP()", kept)
        # The interpreted pair may be the MFP: P has to be committed before it.
        self.assertIn("s->m_fdiv.valid || s->m_efu[0].valid || s->m_efu[1].valid) s->commitReadyPipelines();",
                      kept)

    def test_compiled_blocks_leave_the_q_commit_to_the_interpreter(self) -> None:
        # A hand written Q commit dropped the D/I status bits of DIV by zero.
        nop = (generate.NOP_LOWER, 0x000002FF)
        branch = ((0x20 << 25) | 1, 0x000002FF)  # B 24
        code = fake_blob({0: nop, 8: branch, 16: nop,
                          24: (generate.NOP_LOWER, generate.E_BIT | 0x2FF), 32: nop})
        out = generate.render(code, [0])
        self.assertNotIn("s->m_state.q = s->m_fdiv.value", out)
        self.assertIn("(s->m_fdiv.valid && s->m_cycle >= s->m_fdiv.readyCycle)) s->commitReadyPipelines();", out)

    def test_every_itof_and_ftoi_scale_is_lifted(self) -> None:
        scales = {0x10: "", 0x11: " / 16.0f", 0x12: " / 4096.0f", 0x13: " / 32768.0f",
                  0x14: "", 0x15: " * 16.0f", 0x16: " * 4096.0f", 0x17: " * 32768.0f"}
        for sop, scale in scales.items():
            upper = (0xF << 21) | (1 << 16) | (2 << 11) | ((sop >> 2) << 6) | 0x3C | (sop & 3)
            emitted = emit_cpp.try_emit_upper(upper)
            self.assertIsNotNone(emitted, f"special op {sop:#x}")
            self.assertIn(f"){scale}", emitted[0][1], f"special op {sop:#x}")


NOP_PAIR = (generate.NOP_LOWER, 0x000002FF)
END_PAIR = (generate.NOP_LOWER, generate.E_BIT | 0x2FF)


def iaddiu(it: int, is_: int) -> tuple[int, int]:
    return ((0x08 << 25) | (it << 16) | (is_ << 11) | 1, 0x000002FF)


def ibne(is_: int, it: int, offset: int) -> tuple[int, int]:
    return ((0x29 << 25) | (it << 16) | (is_ << 11) | (offset & 0x7FF), 0x000002FF)


class ViWriteBeforeBranchTest(unittest.TestCase):
    def test_branch_reads_the_value_from_before_the_write(self) -> None:
        code = fake_blob({0: iaddiu(1, 1), 8: ibne(1, 2, -2), 16: NOP_PAIR, 24: END_PAIR, 32: NOP_PAIR})
        out = generate.render(code, [0])
        self.assertIn("const int32_t viBackup = s->m_state.vi[1];", out)
        self.assertIn("static_cast<int16_t>(viBackup) != static_cast<int16_t>(s->m_state.vi[2])", out)

    def test_backup_is_taken_before_a_chain_of_writes(self) -> None:
        code = fake_blob({0: iaddiu(1, 1), 8: iaddiu(1, 2), 16: ibne(1, 2, -3), 24: NOP_PAIR,
                          32: END_PAIR, 40: NOP_PAIR})
        straight, br_pair = generate._build_block(code, 0, {0})
        self.assertEqual(generate._backup_register(code, straight, br_pair), (1, 0))

    def test_branch_on_another_register_needs_no_backup(self) -> None:
        code = fake_blob({0: iaddiu(1, 1), 8: ibne(3, 2, -2), 16: NOP_PAIR, 24: END_PAIR, 32: NOP_PAIR})
        out = generate.render(code, [0])
        self.assertNotIn("viBackup", out)
        self.assertIn("const bool brTaken", out)

    def test_write_stays_out_when_the_branch_is_also_a_jump_target(self) -> None:
        jump_to_16 = ((0x20 << 25) | ((16 - 48) // 8 & 0x7FF), 0x000002FF)
        code = fake_blob({0: NOP_PAIR, 8: iaddiu(1, 1), 16: ibne(1, 2, 2), 24: NOP_PAIR,
                          32: END_PAIR, 40: jump_to_16, 48: NOP_PAIR})
        block = generate._build_block(code, 0, {0, 16, 40})
        self.assertEqual(block, ([0], None))

    def test_delay_slot_write_read_by_the_next_branch_is_not_compiled(self) -> None:
        code = fake_blob({0: ibne(3, 4, 4), 8: iaddiu(1, 1), 16: ibne(1, 2, 1), 24: NOP_PAIR})
        self.assertEqual(generate._build_block(code, 0, {0}), ([], None))

    def test_lqi_pointer_counts_as_a_delayed_write(self) -> None:
        lqi = (0x40 << 25) | (0xF << 21) | (1 << 16) | (5 << 11) | (0x0D << 6) | 0x3C
        self.assertEqual(generate.delayed_vi_write(lqi), 5)


class XgkickInFlightTest(unittest.TestCase):
    def test_compiled_pairs_keep_the_transfer_moving(self) -> None:
        code = fake_blob({0: NOP_PAIR, 8: ibne(3, 2, -2), 16: NOP_PAIR, 24: END_PAIR, 32: NOP_PAIR})
        out = generate.render(code, [0])
        advance = "if (s->m_xgkick.active) s->advanceOneCycle(); else ++s->m_cycle; ++ran;"
        self.assertEqual(out.count(advance), out.count("++s->m_cycle; ++ran;"))
        self.assertGreater(out.count(advance), 0)
        self.assertNotIn("m_xgkick.active ||", out)


class MacFlagReadTest(unittest.TestCase):
    def loop_with_fmand_in_the_delay_slot(self) -> bytes:
        ibltz = (0x2C << 25) | (11 << 11) | 6
        fmand = (0x1A << 25) | (13 << 16) | (13 << 11)
        return fake_blob({0: (ibltz, 0x2FF), 8: (fmand, 0x2FF), 16: END_PAIR, 24: NOP_PAIR})

    def test_branch_with_fmand_delay_slot_is_compiled_only_when_asked(self) -> None:
        code = self.loop_with_fmand_in_the_delay_slot()
        self.assertNotIn("bb_0000", generate.render(code, [0]))
        out = generate.render(code, [0], lift_mac_reads=True)
        self.assertIn("bb_0000", out)
        self.assertIn("s->m_state.mac & ", out)

    def test_each_mac_read_mirrors_the_interpreter(self) -> None:
        expected = {0x18: " == static_cast<uint32_t>", 0x1A: "s->m_state.mac & ", 0x1B: "s->m_state.mac | "}
        for op, text in expected.items():
            lower = (op << 25) | (5 << 16) | (7 << 11)
            lines, writes_fdiv = emit_cpp.try_emit_lower_nonbranch(lower, 0x2FF, lift_mac_reads=True)
            self.assertIn(text, lines[0])
            self.assertIn("s->m_state.vi[5] = ", lines[0])
            self.assertFalse(writes_fdiv)
            self.assertIsNone(emit_cpp.try_emit_lower_nonbranch(lower, 0x2FF))


class NativeVertexHookTest(unittest.TestCase):
    def test_hook_is_refused_for_another_blob(self) -> None:
        code = fake_blob({0: NOP_PAIR, 8: END_PAIR, 16: NOP_PAIR})
        with self.assertRaisesRegex(ValueError, "--native-vertex-hook.*esperado 0x982a4a9d7f7d06d6"):
            generate.render(code, [0], native_vertex_hook=True)

    def test_hook_runs_before_the_block_lookup(self) -> None:
        body = generate.dispatch_body("", "", generate.NATIVE_VERTEX_HOOK)
        self.assertLess(body.index("runNativeCommand(context)"), body.index("const BlockFn fn = table"))


class ClipPassHookTest(unittest.TestCase):
    def test_hook_is_refused_for_another_blob(self) -> None:
        code = fake_blob({0: NOP_PAIR, 8: END_PAIR, 16: NOP_PAIR})
        with self.assertRaisesRegex(ValueError, "esperado 0x982a4a9d7f7d06d6"):
            generate.render(code, [0], clip_pass_hook=True)

    def test_hook_runs_before_the_block_lookup(self) -> None:
        body = generate.dispatch_body("", "", generate.CLIP_PASS_HOOK)
        self.assertLess(body.index("passClipperThrough(context)"), body.index("const BlockFn fn = table"))
        self.assertLess(body.index("kSegmentClipperEntryPc) m_clipPassLive = false;"),
                        body.index("const BlockFn fn = table"))
        self.assertNotIn("passClipperThrough", generate.dispatch_body("", ""))


class WriteIfChangedTest(unittest.TestCase):
    def test_same_text_keeps_the_file_untouched(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "out.inc"
            self.assertTrue(generate.write_if_changed(target, "a"))
            os.utime(target, (1000, 1000))
            # An untouched mtime is what keeps ninja from recompiling the unity.
            self.assertFalse(generate.write_if_changed(target, "a"))
            self.assertEqual(target.stat().st_mtime, 1000)
            self.assertTrue(generate.write_if_changed(target, "b"))
            self.assertEqual(target.read_text(), "b")


if __name__ == "__main__":
    unittest.main()
