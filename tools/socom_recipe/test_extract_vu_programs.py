import json
import struct
import tempfile
import unittest
from pathlib import Path

import extract_vu_programs as x


def mpg(dest_byte: int, code: bytes) -> bytes:
    """One VIF MPG packet; NUM and the destination count 8-byte pairs."""
    word = (0x4A << 24) | ((len(code) // 8 & 0xFF) << 16) | (dest_byte // 8)
    return struct.pack("<I", word) + code


FIRST = bytes(range(1, 129))
SECOND = bytes(range(129, 193))


class ExtractTest(unittest.TestCase):
    def test_joins_the_packets_of_one_upload_across_vif_nops(self):
        image = FIRST + SECOND + bytes(64)
        elf = bytes(16) + mpg(0, FIRST) + bytes(4) + mpg(128, SECOND) + struct.pack("<I", 0x11000000)
        found = x.find_program(x.mpg_uploads(elf), len(image), x.code_hash(image))
        self.assertEqual(found, image)

    def test_lays_a_second_upload_over_the_first(self):
        image = SECOND + FIRST[64:] + bytes(128)
        stop = struct.pack("<I", 0x11000000)
        elf = mpg(0, FIRST) + stop + mpg(0, SECOND) + stop
        found = x.find_program(x.mpg_uploads(elf), len(image), x.code_hash(image))
        self.assertEqual(found, image)

    def test_returns_nothing_when_no_combination_matches(self):
        self.assertIsNone(x.find_program(x.mpg_uploads(mpg(0, FIRST)), 256, 1234))

    def test_writes_the_capture_layout_the_generators_read(self):
        image = FIRST + bytes(128)
        with tempfile.TemporaryDirectory() as folder:
            known = [{"unit": "vu0", "hash": "named-by-runtime", "fingerprint": f"{x.code_hash(image):016x}",
                      "size": 256, "entries": [0, 96]}]
            x.write_captures(mpg(0, FIRST), known, Path(folder))
            blob = Path(folder) / "vu0_progs" / f"{known[0]['hash']}.bin"
            self.assertEqual(blob.read_bytes(), image)
            inventory = json.loads((blob.parent / "inventory.json").read_text())
            self.assertEqual([p["startPC"] for p in inventory], [0, 96])

    def test_names_the_missing_program(self):
        known = [{"unit": "vu1", "hash": "00000000000000ab", "fingerprint": "cd", "size": 256, "entries": [0]}]
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(ValueError, "00000000000000ab"):
                x.write_captures(mpg(0, FIRST), known, Path(folder))


if __name__ == "__main__":
    unittest.main()
