import unittest

import resumo_pares

LINES = [
    "on_1: fps do jogo 42.44, velocidade 0.706x, dt 16.65 ms | FINISH/s 84.74",
    "off_1: fps do jogo 27.96, velocidade 0.465x, dt 16.65 ms | FINISH/s 55.99",
    "on_2: fps do jogo 45.56, velocidade 0.758x, dt 16.65 ms | FINISH/s 91.08",
    "off_2: fps do jogo 30.08, velocidade 0.501x, dt 16.65 ms | FINISH/s 60.18",
    "pgo_on_3: fps do jogo 41.00, velocidade 0.700x, dt 16.65 ms | FINISH/s 82.00",
]


class ParseRunsTest(unittest.TestCase):
    def test_groups_by_label_without_the_round_number(self) -> None:
        runs = resumo_pares.parse_runs(LINES)
        self.assertEqual(runs, {"on": [42.44, 45.56], "off": [27.96, 30.08], "pgo_on": [41.0]})

    def test_a_line_without_a_measurement_names_itself(self) -> None:
        with self.assertRaisesRegex(ValueError, "RuntimeError: RDRAM"):
            resumo_pares.parse_runs(LINES + ["RuntimeError: RDRAM não encontrada"])


class SummaryTest(unittest.TestCase):
    def test_median_and_range_per_label_in_first_seen_order(self) -> None:
        text = resumo_pares.summary(resumo_pares.parse_runs(LINES))
        self.assertEqual(text.splitlines(), [
            "on: mediana 44.00 (min 42.44, max 45.56, 2 rodadas)",
            "off: mediana 29.02 (min 27.96, max 30.08, 2 rodadas)",
            "pgo_on: mediana 41.00 (min 41.00, max 41.00, 1 rodadas)",
        ])


RANGED = [
    "on_1: fps do jogo 40.00, min 30.00, max 48.00, velocidade 0.7x | FINISH/s 80",
    "on_2: fps do jogo 44.00, min 28.00, max 52.00, velocidade 0.7x | FINISH/s 88",
]


class WithinRunRangeTest(unittest.TestCase):
    def test_summary_adds_the_lowest_and_highest_fps_seen_inside_the_runs(self) -> None:
        runs = resumo_pares.parse_runs(RANGED)
        ranges = resumo_pares.parse_ranges(RANGED)
        self.assertEqual(runs, {"on": [40.0, 44.0]})
        self.assertEqual(ranges, {"on": [(30.0, 48.0), (28.0, 52.0)]})
        self.assertEqual(resumo_pares.summary(runs, ranges),
                         "on: mediana 42.00 (rodadas 40.00 a 44.00, 2 rodadas) | dentro das rodadas: min 28.00, max 52.00")

    def test_old_lines_without_min_max_keep_the_old_format(self) -> None:
        self.assertEqual(resumo_pares.parse_ranges(LINES), {})


if __name__ == "__main__":
    unittest.main()
