import unittest

import fatias_fps

LOG = "[perf] FPS: 30.0 game\nalvo 60 ligado\n[perf] FPS: 56.0 game\n[perf] FPS: 55.0 game\n[perf] FPS: 41.0 game\n[perf] FPS: 10.0 game\n"


class FpsBandsTest(unittest.TestCase):
    def test_only_samples_after_the_marker_count(self) -> None:
        self.assertEqual(fatias_fps.game_fps_samples(LOG, 'alvo 60 ligado'), [56.0, 55.0, 41.0, 10.0])

    def test_shares_add_up_to_the_whole_time(self) -> None:
        shares = dict(fatias_fps.band_shares([56.0, 55.0, 41.0, 10.0]))
        self.assertEqual((shares['55 ou mais'], shares['40 a 45'], shares['menos de 30']), (50.0, 25.0, 25.0))

    def test_log_without_samples_is_an_error(self) -> None:
        with self.assertRaises(ValueError):
            fatias_fps.game_fps_samples('nada')
