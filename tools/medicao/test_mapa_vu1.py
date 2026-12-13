import unittest

import mapa_vu1

RUNNER = "ps2EntryRunner_use"


def line(tid: int, symbol: str, offset: int, dso: str = RUNNER) -> str:
    return f" {tid}      55f3bb282515 {symbol} (/build/{dso}+0x{offset:x})"


class MapaVu1Test(unittest.TestCase):
    def test_keeps_only_runner_samples_of_the_vu1_thread(self) -> None:
        text = "\n".join([
            line(10, "VU1Interpreter::stepPair(int)", 0x20),
            line(10, "memcpy", 0x30, dso="libc.so.6"),
            line(10, "GifArbiter::submit(int)", 0x40),
            line(11, "gsHashTextureSource(int)", 0x50),
        ])
        samples = mapa_vu1.vu1_thread(mapa_vu1.parse_samples(text, RUNNER))
        self.assertEqual([s.offset for s in samples], [0x20, 0x40])

    def test_without_vu1_samples_the_error_names_the_count(self) -> None:
        samples = mapa_vu1.parse_samples(line(1, "main", 0x10), RUNNER)
        with self.assertRaisesRegex(ValueError, "em 1 amostras"):
            mapa_vu1.vu1_thread(samples)

    def test_flag_work_is_not_counted_as_interpreter(self) -> None:
        self.assertEqual(mapa_vu1.kind_of("VU1Interpreter::commitReadyPipelines()"), "flags e pipeline")
        self.assertEqual(mapa_vu1.kind_of("VU1Interpreter::execUpper(unsigned int)"), "interpretador")
        self.assertEqual(mapa_vu1.kind_of("VU1Interpreter::runCompiledPair(int)::{lambda()#1}"),
                         "blocos compilados")

    def test_inc_line_maps_to_the_enclosing_block(self) -> None:
        inc = "// head\n    auto bb_0010 = [](int) {\n x\n    };\n    auto bb_2BD8 = [](int) {\n y\n"
        starts, names = mapa_vu1.block_lines(inc)
        self.assertIsNone(mapa_vu1.block_at(1, starts, names))
        self.assertEqual(mapa_vu1.block_at(3, starts, names), "bb_0010")
        self.assertEqual(mapa_vu1.block_at(6, starts, names), "bb_2BD8")


if __name__ == "__main__":
    unittest.main()
