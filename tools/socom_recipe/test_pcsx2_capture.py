import os
import socket
import struct
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

import pcsx2_capture as capture
from pine_client import PineClient, socket_paths


class FakeEngineClient:
    """Answers zeros until the third read, then the engine header."""

    def __init__(self) -> None:
        self.reads = 0

    def read32(self, address: int) -> bytes:
        self.reads += 1
        return capture.ENGINE_HEADER if self.reads >= 3 else bytes(4)


class CaptureTest(unittest.TestCase):
    def test_waits_for_the_header_and_then_lets_it_settle(self):
        pauses = []
        capture.wait_for_engine(FakeEngineClient(), clock=lambda: 0.0, pause=pauses.append)
        self.assertEqual(pauses, [0.05, 0.05, capture.SETTLE_SECONDS])

    def test_gives_up_when_the_header_never_shows(self):
        ticks = iter([0.0, 1000.0])
        with self.assertRaisesRegex(TimeoutError, "engine"):
            capture.wait_for_engine(FakeEngineClient(), clock=lambda: next(ticks), pause=lambda s: None)

    def test_restores_the_emulator_settings_after_an_error(self):
        with tempfile.TemporaryDirectory() as folder:
            ini = Path(folder) / "PCSX2.ini"
            ini.write_text("[EmuCore]\nEnablePINE = false\n")
            with self.assertRaises(KeyError), capture.pine_enabled(ini):
                self.assertIn("EnablePINE = true", ini.read_text())
                raise KeyError("boom")
            self.assertIn("EnablePINE = false", ini.read_text())
            self.assertEqual(list(Path(folder).iterdir()), [ini])

    def test_picks_a_slot_the_player_is_not_using(self):
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / f"{capture.SERIAL} (D7CFDCCF).01.p2s").write_bytes(b"x")
            self.assertEqual(capture.free_slot(Path(folder)), 2)

    def test_command_words_exposes_xdg_run_for_flatpak(self):
        with mock.patch.dict(os.environ, {"XDG_RUNTIME_DIR": "/run/user/1234", "WAYLAND_DISPLAY": ""}, clear=False):
            self.assertEqual(
                capture.command_words("flatpak run net.pcsx2.PCSX2"),
                ["flatpak", "run", "--env=XDG_RUNTIME_DIR=/run/user/1234/app/net.pcsx2.PCSX2", "net.pcsx2.PCSX2"],
            )


class PineClientTest(unittest.TestCase):
    def test_frames_a_read_and_returns_the_data(self):
        ours, emulator = socket.socketpair()
        seen = []

        def serve() -> None:
            seen.append(emulator.recv(64))
            emulator.sendall(struct.pack("<IB", 9, 0) + b"MWo3")

        thread = threading.Thread(target=serve)
        thread.start()
        with ours, emulator:
            self.assertEqual(PineClient(ours).read32(0x1F6F00), b"MWo3")
            thread.join()
        self.assertEqual(seen, [struct.pack("<IBI", 9, 2, 0x1F6F00)])

    def test_socket_paths_include_native_and_flatpak(self):
        with mock.patch.dict(os.environ, {"XDG_RUNTIME_DIR": "/run/user/1234"}, clear=False):
            paths = socket_paths()
        self.assertEqual(
            paths[:2],
            [
                "/run/user/1234/pcsx2.sock",
                "/run/user/1234/app/net.pcsx2.PCSX2/pcsx2.sock",
            ],
        )
        self.assertIn("/tmp/pcsx2.sock", paths)


if __name__ == "__main__":
    unittest.main()
