"""Glue the decrypted S3CORE image into the retail SCUS ELF.

Usage: make_merged_elf.py SCUS_975.45 s3core.bin socom_ca_merged.elf
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

S3CORE_BASE = 0x1F6F00
PAYLOAD_OFFSET = 0x196000
PHDR_FMT = "<8I"  # type, offset, vaddr, paddr, filesz, memsz, flags, align
SHDR_FMT = "<10I"  # name, type, flags, addr, offset, size, link, info, align, entsize
PT_LOAD = 1
SEGMENT_ALIGN = 0x1000  # the payload offset is page aligned


def _parse_header(elf: bytes) -> dict[str, int]:
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError(f"not an ELF32 little-endian file: magic={elf[:6]!r}")
    phoff, shoff = struct.unpack_from("<II", elf, 0x1C)
    phentsize, phnum, shentsize, shnum = struct.unpack_from("<HHHH", elf, 0x2A)
    return dict(phoff=phoff, shoff=shoff, phentsize=phentsize, phnum=phnum,
                shentsize=shentsize, shnum=shnum)


def _patch_program_header(elf: bytearray, hdr: dict[str, int], size: int) -> None:
    for i in range(hdr["phnum"]):
        at = hdr["phoff"] + i * hdr["phentsize"]
        ptype, _off, vaddr, paddr, filesz, memsz, flags, _align = struct.unpack_from(PHDR_FMT, elf, at)
        if ptype == PT_LOAD and vaddr == S3CORE_BASE:
            if filesz != 0:
                raise ValueError(f"segment 0x{vaddr:x} already has filesz={filesz}, expected 0 in a retail SCUS")
            struct.pack_into(PHDR_FMT, elf, at, ptype, PAYLOAD_OFFSET, vaddr, paddr, size, max(memsz, size), flags, SEGMENT_ALIGN)
            return
    raise ValueError(f"no PT_LOAD at vaddr 0x{S3CORE_BASE:x}; is this the SOCOM CA SCUS_975.45?")


def _patch_section_header(elf: bytearray, hdr: dict[str, int], size: int) -> None:
    for i in range(hdr["shnum"]):
        at = hdr["shoff"] + i * hdr["shentsize"]
        fields = list(struct.unpack_from(SHDR_FMT, elf, at))
        if fields[3] == S3CORE_BASE:
            fields[4], fields[5] = PAYLOAD_OFFSET, size
            struct.pack_into(SHDR_FMT, elf, at, *fields)
            return
    raise ValueError(f"no section at addr 0x{S3CORE_BASE:x} in the section table")


def merge(scus: bytes, s3core: bytes) -> bytes:
    """Return the merged ELF; raises ValueError on an unexpected SCUS layout."""
    if len(scus) > PAYLOAD_OFFSET:
        raise ValueError(f"SCUS is {len(scus)} bytes, larger than payload offset 0x{PAYLOAD_OFFSET:x}")
    elf = bytearray(scus.ljust(PAYLOAD_OFFSET, b"\0"))
    hdr = _parse_header(elf)
    _patch_program_header(elf, hdr, len(s3core))
    _patch_section_header(elf, hdr, len(s3core))
    return bytes(elf) + s3core


def main(argv: list[str]) -> int:
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    scus, core, out = (Path(p) for p in argv[1:])
    out.write_bytes(merge(scus.read_bytes(), core.read_bytes()))
    print(f"wrote {out} ({out.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
