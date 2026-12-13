import unittest

import direct_vu0
from test_generate_vu0 import NOP_PAIR, vu0_blob

NOP_LOWER, NOP_UPPER, E_BIT = 0x8000033C, 0x2FF, 1 << 30


def upper(op: int, dest: int, ft: int, fs: int, fd: int) -> int:
    return (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | op


def routine(*uppers: int) -> bytes:
    """Entry at 0 that runs `uppers` and ends on an E pair plus delay slot."""
    pairs = {index * 8: (NOP_LOWER, word) for index, word in enumerate(uppers)}
    end = len(uppers) * 8
    pairs.update({end: (NOP_LOWER, E_BIT | NOP_UPPER), end + 8: (NOP_LOWER, NOP_UPPER)})
    return vu0_blob(pairs)


class DirectRoutineTest(unittest.TestCase):
    SUB = upper(0x2C, 0xE, 5, 4, 7)
    MADDW = upper(0x0B, 0xE, 0, 7, 9)

    def test_straight_routine_becomes_a_function(self) -> None:
        text = direct_vu0.render_direct([(routine(self.SUB), [0])])
        self.assertIn("vf[7] = r7;", text)
        self.assertIn("regs.exitPc = 0x0018u;", text)
        self.assertIn("case 0x0000u:", text)

    def test_accumulating_result_is_guarded(self) -> None:
        text = direct_vu0.render_direct([(routine(self.MADDW), [0])])
        self.assertIn("if (!safeSum(v, acc_, 0x7u)) return false;", text)

    def test_leading_branch_is_followed(self) -> None:
        jump = (0x20 << 25) | 3  # from pc 0 to 0x20
        code = vu0_blob({0: (jump, NOP_UPPER), 8: NOP_PAIR, 0x20: (NOP_LOWER, E_BIT | self.SUB),
                         0x28: (NOP_LOWER, NOP_UPPER)})
        self.assertIn("exitPc = 0x0030u;", direct_vu0.render_direct([(code, [0])]))

    def test_flag_read_with_no_visible_fmac_is_not_converted(self) -> None:
        fmand = ((0x1A << 25) | (2 << 16) | (5 << 11), NOP_UPPER)
        code = vu0_blob({0: fmand, 8: (NOP_LOWER, E_BIT | NOP_UPPER), 16: NOP_PAIR})
        self.assertNotIn("case 0x0000u:", direct_vu0.render_direct([(code, [0])]))

    def test_disabled_output_still_defines_the_dispatcher(self) -> None:
        text = direct_vu0.render_direct([])
        self.assertIn("bool vu0RunDirect(", text)
        self.assertNotIn("case ", text)
