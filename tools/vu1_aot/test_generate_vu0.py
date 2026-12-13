import json
import struct
import tempfile
import unittest
from pathlib import Path

import emit_cpp
import generate
import generate_vu0

VU0_SIZE = generate_vu0.VU0_CODE_SIZE
NOP_PAIR = (generate.NOP_LOWER, 0x000002FF)
END_PAIR = (generate.NOP_LOWER, generate.E_BIT | 0x2FF)


def vu0_blob(pairs: dict[int, tuple[int, int]]) -> bytes:
    code = bytearray(VU0_SIZE)
    for pc, words in pairs.items():
        struct.pack_into("<II", code, pc, *words)
    return bytes(code)


class Vu0ControlFlowTest(unittest.TestCase):
    def test_backward_branch_wraps_at_four_kilobytes(self) -> None:
        back = (0x20 << 25) | 0x7FE  # off -2: from pc 0 lands on 0xFF8
        code = vu0_blob({0: (back, 0x2FF), 8: NOP_PAIR, 0xFF8: END_PAIR})
        self.assertIn(0xFF8, generate.reachable_pairs(code, [0]))
        self.assertNotIn(0x3FF8, generate.reachable_pairs(code, [0]))


def special_lower(funct2: int, vt: int, vs: int, dest: int = 0) -> int:
    """Lower special2 encoding as ps2_vu1_lower.cpp decodes it."""
    return (0x40 << 25) | (dest << 21) | (vt << 16) | (vs << 11) | ((funct2 & 0x7C) << 4) | 0x3C | (funct2 & 3)


class LowerSpecialTest(unittest.TestCase):
    def test_mtir_moves_a_register_lane_and_never_reads_memory(self) -> None:
        lines, _ = emit_cpp.try_emit_lower_nonbranch(special_lower(0x3C, vt=6, vs=3, dest=1), 0)
        text = " ".join(lines)
        self.assertIn("s->m_state.vf[3][1]", text)
        self.assertIn("s->m_state.vi[6]", text)
        self.assertNotIn("vuData", text)

    def test_iswr_is_never_dropped(self) -> None:
        emitted = emit_cpp.try_emit_lower_nonbranch(special_lower(0x3F, vt=2, vs=3, dest=8), 0)
        self.assertTrue(emitted is None or emitted[0], "a store must not compile to nothing")


class Vu0RenderTest(unittest.TestCase):
    def blobs(self) -> list[tuple[bytes, list[int]]]:
        first = vu0_blob({0: NOP_PAIR, 8: NOP_PAIR, 16: END_PAIR})
        second = vu0_blob({0x20: NOP_PAIR, 0x28: NOP_PAIR, 0x30: END_PAIR})
        return [(first, [0]), (second, [0x20])]

    def test_emits_one_specialization_per_blob_and_a_dispatcher(self) -> None:
        text = generate_vu0.render_vu0(self.blobs())
        for code, _ in self.blobs():
            digest = f"0x{generate.code_hash(code):016X}ull"
            self.assertIn(f"VU1Interpreter::runVu0Blob<{digest}>", text)
            self.assertIn(f"case {digest}: return runVu0Blob<{digest}>(context);", text)
        self.assertIn("bool VU1Interpreter::hasCompiledVu0(uint64_t hash)", text)
        self.assertNotIn("compiledCodeHash", text)

    def test_four_lane_math_is_emitted_only_when_asked(self) -> None:
        self.assertIn("aotSkipFlags", generate_vu0.render_vu0(self.blobs(), fmac_lanes=True))
        self.assertNotIn("aotSkipFlags", generate_vu0.render_vu0(self.blobs()))

    def test_an_exact_entry_leaves_fast_timing_before_compiled_pairs(self) -> None:
        digest = generate.code_hash(self.blobs()[0][0])
        text = generate_vu0.render_vu0(self.blobs(), [(digest, 0x30)])
        self.assertIn(f"if (hash == 0x{digest:016X}ull && m_state.pc == 0x0030u", text)
        self.assertIn("m_fastTiming = false;", text)
        self.assertNotIn("m_fastTiming = false;", generate_vu0.render_vu0(self.blobs()))

    def test_exact_entry_argument_names_the_bad_value(self) -> None:
        self.assertEqual(generate_vu0.parse_exact_entry("8551b508082255b9:0x30"), (0x8551B508082255B9, 0x30))
        with self.assertRaisesRegex(ValueError, "nope"):
            generate_vu0.parse_exact_entry("nope")

    def test_reads_every_blob_named_by_the_inventory(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            rows = []
            for code, entries in self.blobs():
                name = f"{generate.code_hash(code):016x}"
                Path(folder, f"{name}.bin").write_bytes(code)
                rows += [{"hash": name, "startPC": pc} for pc in entries]
            Path(folder, "inventory.json").write_text(json.dumps(rows))
            loaded = generate_vu0.blobs_from_capture(Path(folder))
        self.assertEqual(sorted(loaded), sorted(self.blobs()))

    def test_refuses_a_blob_of_the_wrong_size(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, "00.bin").write_bytes(b"x" * 8)
            Path(folder, "inventory.json").write_text('[{"hash": "00", "startPC": 0}]')
            with self.assertRaisesRegex(ValueError, "8 bytes"):
                generate_vu0.blobs_from_capture(Path(folder))


if __name__ == "__main__":
    unittest.main()


class Vu0MacReadTest(unittest.TestCase):
    def blobs(self) -> list[tuple[bytes, list[int]]]:
        ibltz = (0x2C << 25) | (11 << 11) | 6
        fmand = (0x1A << 25) | (13 << 16) | (13 << 11)
        code = vu0_blob({0: (ibltz, 0x2FF), 8: (fmand, 0x2FF), 16: END_PAIR, 24: NOP_PAIR, 56: END_PAIR, 64: NOP_PAIR})
        return [(code, [0])]

    def test_mac_reads_stay_interpreted_unless_asked(self) -> None:
        self.assertNotIn("s->m_state.mac & ", generate_vu0.render_vu0(self.blobs()))

    def test_mac_reads_are_compiled_when_asked(self) -> None:
        text = generate_vu0.render_vu0(self.blobs(), lift_mac_reads=True)
        self.assertIn("s->m_state.mac & ", text)


class Vu0ProgramEndTest(unittest.TestCase):
    ADD_END = (generate.NOP_LOWER, generate.E_BIT | 0x2FF)

    def render(self, pairs: dict[int, tuple[int, int]], lift: bool = True) -> str:
        return generate_vu0.render_vu0([(vu0_blob(pairs), [0])], lift_program_end=lift)

    def test_program_end_stays_interpreted_unless_asked(self) -> None:
        text = self.render({0: NOP_PAIR, 8: self.ADD_END, 16: NOP_PAIR}, lift=False)
        self.assertNotIn("haltAfterDelaySlot = true", text)

    def test_end_pair_and_delay_slot_are_compiled(self) -> None:
        text = self.render({0: NOP_PAIR, 8: self.ADD_END, 16: NOP_PAIR})
        self.assertIn("s->m_state.ebit = true;", text)
        self.assertIn("s->m_state.haltAfterDelaySlot = true; s->m_state.pc = 0x0018u;", text)
        self.assertIn("return StepOutcome::Ended;", text)

    def test_a_block_is_emitted_when_the_end_pair_is_the_entry(self) -> None:
        self.assertIn("bb_0000", self.render({0: self.ADD_END, 8: NOP_PAIR}))

    def test_an_untranslatable_delay_slot_keeps_the_end_interpreted(self) -> None:
        branch = ((0x20 << 25) | 1, 0x2FF)
        text = self.render({0: NOP_PAIR, 8: self.ADD_END, 16: branch})
        self.assertNotIn("haltAfterDelaySlot = true", text)
