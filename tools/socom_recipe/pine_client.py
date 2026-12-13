"""The few PINE commands the capture needs (PCSX2 v2.8.2, pcsx2/PINE.cpp)."""
import os
import socket
import struct

READ32 = 2
SAVE_STATE = 9
DEFAULT_SLOT = 28011


def socket_path(slot: int = DEFAULT_SLOT) -> str:
    base = os.path.join(os.environ.get("XDG_RUNTIME_DIR") or "/tmp", "pcsx2.sock")
    return base if slot == DEFAULT_SLOT else f"{base}.{slot}"


def socket_paths(slot: int = DEFAULT_SLOT) -> list[str]:
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR") or "/tmp"
    bases = [
        os.path.join(runtime_dir, "pcsx2.sock"),
        os.path.join(runtime_dir, "app", "net.pcsx2.PCSX2", "pcsx2.sock"),
    ]
    if runtime_dir != "/tmp":
        bases.append("/tmp/pcsx2.sock")
    suffix = "" if slot == DEFAULT_SLOT else f".{slot}"
    seen: list[str] = []
    for base in bases:
        candidate = f"{base}{suffix}"
        if candidate not in seen:
            seen.append(candidate)
    return seen


class PineClient:
    """Example: PineClient.connect(socket_path()).read32(0x1F6F00)."""

    def __init__(self, sock: socket.socket) -> None:
        self._sock = sock

    @classmethod
    def connect(cls, path: str) -> "PineClient":
        sock = socket.socket(socket.AF_UNIX)
        sock.settimeout(3)
        try:
            sock.connect(path)
        except OSError:
            sock.close()
            raise
        return cls(sock)

    def _receive(self, count: int) -> bytes:
        data = b""
        while len(data) < count:
            piece = self._sock.recv(count - len(data))
            if not piece:
                raise OSError(f"PINE closed the connection after {len(data)} of {count} bytes")
            data += piece
        return data

    def _call(self, body: bytes) -> bytes | None:
        """The reply data, or None when the emulator refused the command."""
        self._sock.sendall(struct.pack("<I", len(body) + 4) + body)
        size = struct.unpack("<I", self._receive(4))[0]
        reply = self._receive(size - 4)
        return reply[1:] if reply[0] == 0 else None

    def read32(self, address: int) -> bytes | None:
        return self._call(struct.pack("<BI", READ32, address))

    def save_state(self, slot: int) -> bool:
        return self._call(bytes([SAVE_STATE, slot])) is not None
