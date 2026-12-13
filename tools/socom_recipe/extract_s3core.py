"""Cut the decrypted S3CORE image out of a PCSX2 savestate (.p2s).

Usage: extract_s3core.py "SCUS-97545 (D7CFDCCF).01.p2s" s3core.bin
The savestate must be taken at the logo screen, after the loader decrypted it.
"""
from __future__ import annotations

import sys
import zipfile
from pathlib import Path

S3CORE_BASE = 0x1F6F00
S3CORE_SIZE = 0x5B1E00
EE_MEMORY_MEMBER = "eeMemory.bin"


def cut_image(savestate: Path) -> bytes:
    """Return the S3CORE bytes; needs Python 3.14+ for zstd zip members."""
    try:
        with zipfile.ZipFile(savestate) as archive:
            ee_memory = archive.read(EE_MEMORY_MEMBER)
    except KeyError as err:
        raise ValueError(f"'{savestate}' has no {EE_MEMORY_MEMBER}; expected a PCSX2 .p2s zip") from err
    end = S3CORE_BASE + S3CORE_SIZE
    if len(ee_memory) < end:
        raise ValueError(f"eeMemory is {len(ee_memory)} bytes, need at least {end}")
    image = ee_memory[S3CORE_BASE:end]
    if image[:4] != b"MWo3":
        raise ValueError(f"no 'MWo3' header at 0x{S3CORE_BASE:x} (got {image[:4]!r}); "
                         "take the savestate after the loader finished, at the logo screen")
    return image


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    Path(argv[2]).write_bytes(cut_image(Path(argv[1])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
