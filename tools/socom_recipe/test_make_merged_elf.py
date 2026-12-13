import struct
import unittest

import make_merged_elf as m


def fake_scus() -> bytes:
    """Minimal ELF32 LE with one empty PT_LOAD at the S3CORE base and one section."""
    ehdr = bytearray(52)
    ehdr[:6] = b"\x7fELF\x01\x01"
    phoff, shoff = 52, 52 + 32
    struct.pack_into("<II", ehdr, 0x1C, phoff, shoff)
    struct.pack_into("<HHHH", ehdr, 0x2A, 32, 1, 40, 1)
    ph = struct.pack(m.PHDR_FMT, m.PT_LOAD, 0x100, m.S3CORE_BASE, m.S3CORE_BASE, 0, 0x40, 7, 0x80)
    sh = struct.pack(m.SHDR_FMT, 0, 1, 7, m.S3CORE_BASE, 0x100, 0, 0, 0, 0x80, 0)
    return bytes(ehdr) + ph + sh


class MergeTest(unittest.TestCase):
    def test_payload_is_appended_at_fixed_offset_and_headers_point_to_it(self):
        core = bytes(range(64))
        out = m.merge(fake_scus(), core)
        self.assertEqual(out[m.PAYLOAD_OFFSET:], core)
        _t, off, _v, _p, filesz, memsz, _f, align = struct.unpack_from(m.PHDR_FMT, out, 52)
        self.assertEqual((off, filesz, memsz, align), (m.PAYLOAD_OFFSET, 64, 64, 0x1000))
        sh = struct.unpack_from(m.SHDR_FMT, out, 52 + 32)
        self.assertEqual((sh[4], sh[5]), (m.PAYLOAD_OFFSET, 64))

    def test_rejects_a_file_that_is_not_elf32_le(self):
        with self.assertRaisesRegex(ValueError, "not an ELF32"):
            m.merge(b"MZ" + bytes(100), b"x")

    def test_rejects_scus_without_the_s3core_segment(self):
        bad = bytearray(fake_scus())
        struct.pack_into("<I", bad, 52 + 8, 0x100000)
        with self.assertRaisesRegex(ValueError, "no PT_LOAD at vaddr 0x1f6f00"):
            m.merge(bytes(bad), b"x")


if __name__ == "__main__":
    unittest.main()
