"""Testes de mouse_virtual.py. Uso: python3 -m unittest test_mouse_virtual"""

import struct
import unittest

import mouse_virtual


class ParseSegmentTest(unittest.TestCase):
    def test_reads_duration_and_counts(self) -> None:
        segment = mouse_virtual.parse_segment("2000:6,-3")
        self.assertEqual(segment, mouse_virtual.Segment(2000, 6, -3))

    def test_rejects_text_without_counts(self) -> None:
        with self.assertRaises(ValueError) as caught:
            mouse_virtual.parse_segment("2000")
        self.assertIn("'2000'", str(caught.exception))
        self.assertIn("<ms>:<dx>,<dy>", str(caught.exception))

    def test_rejects_negative_duration(self) -> None:
        with self.assertRaises(ValueError) as caught:
            mouse_virtual.parse_segment("-5:1,1")
        self.assertIn("'-5:1,1'", str(caught.exception))


class ReportsTest(unittest.TestCase):
    def test_one_report_per_period(self) -> None:
        segments = [mouse_virtual.Segment(1000, 4, 0), mouse_virtual.Segment(500, 0, 0)]
        reports = mouse_virtual.reports(segments, 125)
        self.assertEqual(len(reports), 125 + 62)
        self.assertEqual(reports[0], (4, 0))
        self.assertEqual(reports[-1], (0, 0))
        self.assertEqual(sum(dx for dx, _ in reports), 500)

    def test_rejects_rate_out_of_range(self) -> None:
        with self.assertRaises(ValueError) as caught:
            mouse_virtual.reports([], 0)
        self.assertIn("0", str(caught.exception))


class PackTest(unittest.TestCase):
    def test_motion_report_ends_with_sync(self) -> None:
        packed = mouse_virtual.pack_report(5, -2)
        size = struct.calcsize(mouse_virtual.EVENT_FORMAT)
        events = [struct.unpack_from(mouse_virtual.EVENT_FORMAT, packed, i)[2:]
                  for i in range(0, len(packed), size)]
        self.assertEqual(events, [(2, 0, 5), (2, 1, -2), (0, 0, 0)])

    def test_still_report_is_empty(self) -> None:
        self.assertEqual(mouse_virtual.pack_report(0, 0), b"")


if __name__ == "__main__":
    unittest.main()
