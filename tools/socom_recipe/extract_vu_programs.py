#!/usr/bin/env python3
"""Rebuilds the VU0/VU1 microprograms from the merged ELF, without playing.

Usage: extract_vu_programs.py socom_ca_merged.elf OUTPUT_FOLDER
"""
import json
import struct
import sys
from itertools import permutations
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "vu1_aot"))
from generate import code_hash  # noqa: E402  (needs the path above)

VIF_MPG = 0x4A
VIF_NOP = 0
PAIR_BYTES = 8
# Shorter runs are words that merely look like an MPG tag.
SMALLEST_UPLOAD = 64
KNOWN_PROGRAMS = Path(__file__).with_name("vu_programs.json")

Upload = list[tuple[int, bytes]]


def _upload_at(elf: bytes, offset: int) -> Upload:
    packets: Upload = []
    while offset + 4 <= len(elf):
        word = struct.unpack_from("<I", elf, offset)[0]
        if (word >> 24) & 0x7F == VIF_MPG:
            size = (((word >> 16) & 0xFF) or 256) * PAIR_BYTES
            packets.append(((word & 0xFFFF) * PAIR_BYTES, elf[offset + 4:offset + 4 + size]))
            offset += 4 + size
        elif word == VIF_NOP:
            offset += 4
        else:
            break
    return packets


def mpg_uploads(elf: bytes) -> list[Upload]:
    """Every run of MPG packets in the file, in file order."""
    uploads = []
    for offset in range(0, len(elf) - 3, 4):
        if elf[offset + 3] & 0x7F != VIF_MPG:
            continue
        upload = _upload_at(elf, offset)
        if sum(len(code) for _, code in upload) >= SMALLEST_UPLOAD:
            uploads.append(upload)
    return uploads


def _image(size: int, uploads: tuple[Upload, ...]) -> bytes:
    image = bytearray(size)
    for upload in uploads:
        for dest, code in upload:
            image[dest:dest + len(code)] = code
    return bytes(image)


def find_program(uploads: list[Upload], size: int, wanted: int) -> bytes | None:
    """The micro memory holding `wanted`: one upload, or one laid over another."""
    fitting = [u for u in uploads if all(dest + len(code) <= size for dest, code in u)]
    for count in (1, 2):
        for chosen in permutations(fitting, count):
            image = _image(size, chosen)
            if code_hash(image) == wanted:
                return image
    return None


def write_captures(elf: bytes, known: list[dict], output: Path) -> None:
    """Writes <unit>_progs/<hash>.bin and inventory.json, as a recorded run would.

    `hash` is the name the runtime gives the program; `fingerprint` is the
    code_hash() of its bytes, which is not the same number for the VU1.
    """
    uploads = mpg_uploads(elf)
    inventories: dict[str, list[dict]] = {}
    for program in known:
        image = find_program(uploads, program["size"], int(program["fingerprint"], 16))
        if image is None:
            raise ValueError(f"microprogram {program['hash']} ({program['unit']}) not found in the ELF; "
                             "expected the merged ELF of SOCOM CA SCUS-97545")
        folder = output / f"{program['unit']}_progs"
        folder.mkdir(parents=True, exist_ok=True)
        (folder / f"{program['hash']}.bin").write_bytes(image)
        inventories.setdefault(program["unit"], []).extend(
            {"hash": program["hash"], "startPC": pc} for pc in program["entries"])
    for unit, entries in inventories.items():
        (output / f"{unit}_progs" / "inventory.json").write_text(json.dumps(entries) + "\n")


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    known = json.loads(KNOWN_PROGRAMS.read_text())
    write_captures(Path(sys.argv[1]).read_bytes(), known, Path(sys.argv[2]))
    print(f"{len(known)} microprograms extracted into {sys.argv[2]}")


if __name__ == "__main__":
    main()
