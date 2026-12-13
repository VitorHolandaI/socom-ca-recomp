import tempfile
import unittest
import zipfile
from pathlib import Path

import extract_s3core as e


def make_state(path: Path, header: bytes) -> None:
    ram = bytearray(e.S3CORE_BASE + e.S3CORE_SIZE)
    ram[e.S3CORE_BASE:e.S3CORE_BASE + 4] = header
    with zipfile.ZipFile(path, "w") as z:
        z.writestr(e.EE_MEMORY_MEMBER, bytes(ram))


class ExtractTest(unittest.TestCase):
    def test_cuts_the_image_when_the_header_is_present(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d, "a.p2s")
            make_state(p, b"MWo3")
            image = e.cut_image(p)
            self.assertEqual((len(image), image[:4]), (e.S3CORE_SIZE, b"MWo3"))

    def test_refuses_a_state_taken_before_the_loader_finished(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d, "a.p2s")
            make_state(p, b"\0\0\0\0")
            with self.assertRaisesRegex(ValueError, "no 'MWo3' header"):
                e.cut_image(p)

    def test_refuses_a_zip_without_ee_memory(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d, "a.p2s")
            with zipfile.ZipFile(p, "w") as z:
                z.writestr("other.bin", b"x")
            with self.assertRaisesRegex(ValueError, "no eeMemory.bin"):
                e.cut_image(p)


if __name__ == "__main__":
    unittest.main()
