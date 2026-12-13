import unittest

import perf_familias

REPORT = """\
# Samples: 23K of event 'cycles:u'
#
     5.81%          1330   203431:GameThread  [.] VU1Interpreter::commitReadyPipelines()
     4.35%          1037   203425:ps2EntryRunner_  [.] gsHashTextureSource(GSMem const&)
     0.53%           113   203430:GameThread  [.] FUN_002ef730_0x2ef730(unsigned char*, R5900Context*, PS2Runtime*)
     1.51%           329   203430:GameThread  [.] fegetround
"""


class FamilyTest(unittest.TestCase):
    def test_names_the_part_of_the_emulator(self) -> None:
        self.assertEqual(perf_familias.family("FUN_002ef730_0x2ef730(unsigned char*)"), "jogo (FUN_*)")
        self.assertEqual(perf_familias.family("vu1flags::classifyFmacSimd(VU1State const&)"), "VU")
        self.assertEqual(perf_familias.family("gsHashTextureSource(GSMem const&)"), "GS")
        self.assertEqual(perf_familias.family("fegetround"), "outros")


class ParseReportTest(unittest.TestCase):
    def test_reads_count_thread_and_symbol(self) -> None:
        samples = perf_familias.parse_report(REPORT)
        self.assertEqual(len(samples), 4)
        self.assertEqual(samples[0], perf_familias.Sample(1330, "203431:GameThread",
                                                          "VU1Interpreter::commitReadyPipelines()"))

    def test_a_report_without_samples_says_what_it_expected(self) -> None:
        with self.assertRaisesRegex(ValueError, "pid,symbol"):
            perf_familias.parse_report("# Samples: 0\n")


class SummaryTest(unittest.TestCase):
    def test_threads_by_weight_then_their_families(self) -> None:
        text = perf_familias.summary(perf_familias.parse_report(REPORT))
        lines = text.splitlines()
        self.assertEqual(lines[0], "total 2809 amostras")
        self.assertEqual(lines[1], "203431:GameThread: 1330 (47.3%)")
        self.assertEqual(lines[2], "    VU: 1330 (47.3%)")
        self.assertIn("    jogo (FUN_*): 113 (4.0%)", lines)
        self.assertLess(lines.index("203425:ps2EntryRunner_: 1037 (36.9%)"),
                        lines.index("203430:GameThread: 442 (15.7%)"))


if __name__ == "__main__":
    unittest.main()
