import unittest

import direct_path
from test_direct_vu0 import E_BIT, NOP_LOWER, NOP_UPPER, routine, upper
from test_generate_vu0 import NOP_PAIR, vu0_blob

SUB = upper(0x2C, 0x3, 5, 4, 7)  # SUB.zw vf7, vf4, vf5
FMAND = (0x1A << 25) | (2 << 16) | (5 << 11)
IBEQ_2 = (0x28 << 25) | (0 << 16) | (2 << 11) | 2  # vi2 == vi0: two pairs ahead
END = (NOP_LOWER, E_BIT | NOP_UPPER)


class PathRoutineTest(unittest.TestCase):
    def test_flag_read_takes_the_fmac_issued_four_cycles_before(self) -> None:
        code = vu0_blob({0: (NOP_LOWER, SUB), 8: NOP_PAIR, 16: NOP_PAIR, 24: NOP_PAIR,
                         32: (FMAND, NOP_UPPER), 40: END, 48: NOP_PAIR})
        text = direct_path.path_function("f", code, 0)
        self.assertIn("exactMac<Exact::Sub, 0xCu>(mac0", text)
        self.assertIn("v2 = static_cast<int32_t>(mac0 & static_cast<uint16_t>(v5));", text)

    def test_flag_read_before_any_visible_fmac_is_refused(self) -> None:
        code = vu0_blob({0: (NOP_LOWER, SUB), 8: (FMAND, NOP_UPPER), 16: END, 24: NOP_PAIR})
        self.assertIsNone(direct_path.path_function("f", code, 0))

    def test_conditional_branch_renders_both_paths(self) -> None:
        code = vu0_blob({0: (IBEQ_2, NOP_UPPER), 8: NOP_PAIR, 16: END, 24: (NOP_LOWER, SUB),
                         32: END, 40: NOP_PAIR})
        text = direct_path.path_function("f", code, 0)
        self.assertIn("if (taken0)", text)
        self.assertEqual(text.count("return true;"), 2)

    def test_backward_branch_is_refused(self) -> None:
        back = (0x28 << 25) | (2 << 11) | 0x7FE
        code = vu0_blob({0: NOP_PAIR, 8: (back, NOP_UPPER), 16: NOP_PAIR, 24: END, 32: NOP_PAIR})
        self.assertIsNone(direct_path.path_function("f", code, 0))

    def test_q_read_before_the_divide_finishes_is_refused(self) -> None:
        div = 0x80000000 | 0x3BC | (7 << 16) | (6 << 11)
        mulq = upper(0x1C, 0xE, 0, 4, 7)
        code = vu0_blob({0: (div, NOP_UPPER), 8: (NOP_LOWER, mulq), 16: END, 24: NOP_PAIR})
        self.assertIsNone(direct_path.path_function("f", code, 0))

    def test_straight_vector_routine_is_also_accepted(self) -> None:
        self.assertIn("exitPc = 0x0018u;", direct_path.path_function("f", routine(SUB), 0))
