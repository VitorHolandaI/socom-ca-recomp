#!/usr/bin/env python3
"""Boots your disc in PCSX2 and saves the state the build needs, by itself.

Usage: pcsx2_capture.py PCSX2_PROGRAM PCSX2_DATA_FOLDER DISC.iso OUTPUT.p2s
"""
import contextlib
import os
import shlex
import shutil
import subprocess
import sys
import time
from pathlib import Path

from pine_client import PineClient, socket_paths

ENGINE_HEADER_ADDRESS = 0x1F6F00
ENGINE_HEADER = b"MWo3"
# Measured on 2.8.2: at +0.5 s the engine is half loaded (716 thousand bytes
# differ), at +2 s only 10 do, at +4 s it has started changing again (8157).
SETTLE_SECONDS = 2.0
BOOT_LIMIT_SECONDS = 120.0
SERIAL = "SCUS-97545"


@contextlib.contextmanager
def pine_enabled(ini: Path):
    """Turns EnablePINE on for one run and puts the file back, even on error."""
    if not ini.is_file():
        raise ValueError(f"'{ini}' not found; open PCSX2 once and set up your BIOS")
    original = ini.read_text()
    if "EnablePINE = " not in original:
        raise ValueError(f"'{ini}' has no EnablePINE key; expected PCSX2 2.8 or newer")
    backup = ini.with_suffix(".ini.socom-backup")
    backup.write_text(original)
    try:
        ini.write_text(original.replace("EnablePINE = false", "EnablePINE = true"))
        yield
    finally:
        ini.write_text(original)
        backup.unlink()


def slot_files(states: Path, slot: int) -> list[Path]:
    return sorted(states.glob(f"{SERIAL}*.{slot:02d}.p2s"))


def free_slot(states: Path) -> int:
    """A slot with no state of this game, so nothing of the player is lost."""
    for slot in range(1, 11):
        if not slot_files(states, slot):
            return slot
    raise ValueError(f"all 10 {SERIAL} slots in '{states}' are taken; free one")


def wait_for_engine(client: PineClient, clock=time.monotonic, pause=time.sleep) -> None:
    limit = clock() + BOOT_LIMIT_SECONDS
    while client.read32(ENGINE_HEADER_ADDRESS) != ENGINE_HEADER:
        if clock() > limit:
            raise TimeoutError(f"the game did not load its engine within {BOOT_LIMIT_SECONDS:.0f} s")
        pause(0.05)
    pause(SETTLE_SECONDS)


def connect_when_ready(game: subprocess.Popen) -> PineClient:
    limit = time.monotonic() + BOOT_LIMIT_SECONDS
    paths = socket_paths()
    while time.monotonic() < limit:
        if game.poll() is not None:
            raise RuntimeError(f"PCSX2 exited with code {game.returncode} before connecting")
        for path in paths:
            with contextlib.suppress(OSError):
                return PineClient.connect(path)
        time.sleep(0.2)
    raise TimeoutError(f"no PINE at {', '.join(paths)} after {BOOT_LIMIT_SECONDS:.0f} s")


def written_state(states: Path, slot: int) -> Path:
    """Waits for the save, which the emulator does after it replies."""
    limit, size = time.monotonic() + 30, -1
    while time.monotonic() < limit:
        time.sleep(0.5)
        found = slot_files(states, slot)
        if found and found[0].stat().st_size == size and size > 0:
            return found[0]
        size = found[0].stat().st_size if found else -1
    raise TimeoutError(f"PCSX2 did not write slot {slot} in '{states}'")


def command_words(program: str) -> list[str]:
    """A file path stays whole; "flatpak run net.pcsx2.PCSX2" is split."""
    if Path(program).is_file():
        return [program]
    words = shlex.split(program)
    if words[:2] == ["flatpak", "run"] and not any(w.startswith("--env=XDG_RUNTIME_DIR=") for w in words):
        runtime_dir = os.environ.get("XDG_RUNTIME_DIR")
        if runtime_dir:
            extra = [f"--env=XDG_RUNTIME_DIR={runtime_dir}/app/net.pcsx2.PCSX2"]
            wayland = os.environ.get("WAYLAND_DISPLAY")
            if wayland and not wayland.startswith("/"):
                extra.append(f"--env=WAYLAND_DISPLAY={runtime_dir}/{wayland}")
            words = [*words[:2], *extra, *words[2:]]
    return words


def capture(program: str, data: Path, iso: Path, output: Path) -> None:
    states = data / "sstates"
    states.mkdir(exist_ok=True)
    slot = free_slot(states)
    with pine_enabled(data / "inis" / "PCSX2.ini"):
        game = subprocess.Popen([*command_words(program), "-batch", "-fullscreen", "--", str(iso)],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            client = connect_when_ready(game)
            wait_for_engine(client)
            if not client.save_state(slot):
                raise RuntimeError(f"PCSX2 refused to save slot {slot}")
            state = written_state(states, slot)
            output.parent.mkdir(parents=True, exist_ok=True)
            # Ours alone: move it so the player's slot stays free.
            shutil.move(state, output)
        finally:
            game.terminate()
            try:
                game.wait(15)
            except subprocess.TimeoutExpired:
                game.kill()


def main() -> None:
    if len(sys.argv) != 5:
        raise SystemExit(__doc__)
    program, data, iso, output = sys.argv[1], *(Path(a) for a in sys.argv[2:])
    capture(program, data, iso, output)
    print(f"savestate written to {output}")


if __name__ == "__main__":
    main()
