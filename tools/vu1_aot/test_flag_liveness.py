import unittest

import generate
from flag_liveness import unread_fmac_pcs
from test_generate import NOP_PAIR, fake_blob

FMAC = (generate.NOP_LOWER, (0xF << 21) | (2 << 16) | (1 << 11) | (3 << 6) | 0x28)
END = (generate.NOP_LOWER, generate.E_BIT | 0x2FF)
FMAND = ((0x1A << 25) | (1 << 16) | (2 << 11), 0x2FF)
FSAND = ((0x16 << 25) | (1 << 16) | 0xFF, 0x2FF)


def program(pairs: list[tuple[int, int]]) -> bytes:
    return fake_blob({index * 8: pair for index, pair in enumerate(pairs)})


class UnreadFmacTest(unittest.TestCase):
    def test_reader_keeps_the_newest_ripe_fmac(self) -> None:
        code = program([FMAC, FMAC, *[NOP_PAIR] * 4, FMAND, END, NOP_PAIR])
        self.assertEqual(unread_fmac_pcs(code, [0]), {0})

    def test_reader_keeps_every_fmac_a_stall_could_expose(self) -> None:
        code = program([*[FMAC] * 6, FMAND, END, NOP_PAIR])
        self.assertEqual(unread_fmac_pcs(code, [0]), {0, 8})

    def test_program_end_keeps_the_last_flags(self) -> None:
        code = program([*[FMAC] * 6, END, NOP_PAIR])
        unread = unread_fmac_pcs(code, [0])
        self.assertIn(0, unread)
        self.assertNotIn(40, unread)

    def test_status_reader_disables_the_optimization(self) -> None:
        code = program([FMAC, FMAC, *[NOP_PAIR] * 4, FSAND, END, NOP_PAIR])
        self.assertEqual(unread_fmac_pcs(code, [0]), set())

    def test_render_marks_only_unread_fmac_pairs(self) -> None:
        code = program([FMAC, FMAC, *[NOP_PAIR] * 4, FMAND, END, NOP_PAIR])
        out = generate.render(code, [0], interpret_unliftable=True)
        self.assertEqual(out.count("s->m_flagsUnread = s->m_lazyFlags;"), 1)
        self.assertEqual(out.count("s->m_flagsUnread = false;"), 1)


if __name__ == "__main__":
    unittest.main()
