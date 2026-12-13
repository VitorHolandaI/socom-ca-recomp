import struct
import unittest

import disasm
from program_flow import CODE_SIZE

NOP_UPPER = 0x000002FF


class DisasmTest(unittest.TestCase):
    def test_words_taken_from_the_socom_blob(self) -> None:
        # Pares reais do laço em 0x2CA0..0x2CD0.
        self.assertEqual(disasm.lower_text(0x300D6800, 0x2CA0), "FMEQ vi13, vi13")
        self.assertEqual(disasm.lower_text(0x340D6800, 0x2CC8), "FMAND vi13, vi13")
        self.assertEqual(disasm.lower_text(0x58005806, 0x2CC0), "IBLTZ vi11, 0x2CF8")
        self.assertEqual(disasm.lower_text(0x100D0010, 0x2CB8), "IADDIU vi13, vi0, 16")
        self.assertEqual(disasm.upper_text(NOP_UPPER), "NOP")

    def test_negative_immediates_and_destinations(self) -> None:
        lq = (0x00 << 25) | (0xF << 21) | (5 << 16) | (3 << 11) | 0x7FF
        self.assertEqual(disasm.lower_text(lq, 0), "LQ.xyzw vf5, -1(vi3)")
        madd = (0xE << 21) | (2 << 16) | (4 << 11) | (6 << 6) | 0x29
        self.assertEqual(disasm.upper_text(madd), "MADD.xyz vf6, vf4, vf2")

    def test_broadcast_and_special_upper_forms(self) -> None:
        mulax = (0xF << 21) | (7 << 16) | (1 << 11) | 0x1BC
        self.assertEqual(disasm.upper_text(mulax), "MULAx.xyzw ACC, vf1, vf7.x")
        itof4 = (0xF << 21) | (9 << 16) | (8 << 11) | 0x13D
        self.assertEqual(disasm.upper_text(itof4), "ITOF4.xyzw vf9, vf8")

    def test_command_follows_the_jump_table(self) -> None:
        code = bytearray(CODE_SIZE)
        entry = disasm.COMMAND_TABLE + 8 * 10
        struct.pack_into("<II", code, entry, (0x20 << 25) | 9, NOP_UPPER)
        target = entry + 8 + 9 * 8
        self.assertEqual(disasm.command_target(bytes(code), 10), target)
        struct.pack_into("<II", code, target + 8, 0x20 << 25, NOP_UPPER)
        self.assertEqual(disasm.straight_end(bytes(code), target), target + 24)

    def test_command_without_a_branch_is_refused(self) -> None:
        with self.assertRaisesRegex(ValueError, "comando 12: par em 0x17F8"):
            disasm.command_target(bytes(CODE_SIZE), 12)


if __name__ == "__main__":
    unittest.main()
