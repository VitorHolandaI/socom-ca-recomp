"""Mouse virtual (uinput) só com REL_X/REL_Y, para testar a mira sem janela.

Sem botão o udev não o marca como mouse: o cursor do desktop não se mexe.
Escreve o nó criado em --no-arquivo e toca os trechos <ms>:<dx>,<dy>.
Uso: python3 -I mouse_virtual.py --no-arquivo no.txt 5000:0,0 2000:6,0
"""

import argparse
import fcntl
import glob
import os
import struct
import sys
import time
from typing import NamedTuple

UI_DEV_CREATE = 0x5501
UI_DEV_DESTROY = 0x5502
UI_DEV_SETUP = 0x405C5503
UI_SET_EVBIT = 0x40045564
UI_SET_RELBIT = 0x40045566
UI_GET_SYSNAME_64 = 0x8040552C
EV_SYN, EV_REL = 0, 2
REL_X, REL_Y = 0, 1
BUS_VIRTUAL = 0x06
EVENT_FORMAT = "qqHHi"      # struct input_event de 64 bits
DEVICE_NAME = b"ps2x-mouse-virtual"
MAX_HZ = 8000


class Segment(NamedTuple):
    milliseconds: int
    dx: int
    dy: int


def parse_segment(text: str) -> Segment:
    """'2000:6,-3' vira 2 s emitindo 6,-3 por relatório."""
    try:
        duration, counts = text.split(":")
        dx, dy = counts.split(",")
        segment = Segment(int(duration), int(dx), int(dy))
    except ValueError as error:
        raise ValueError(f"trecho inválido: {text!r}, esperado <ms>:<dx>,<dy> (ex.: 2000:6,0)") from error
    if segment.milliseconds < 0:
        raise ValueError(f"trecho inválido: {text!r}, esperado <ms>:<dx>,<dy> com ms >= 0")
    return segment


def reports(segments: list[Segment], hz: int) -> list[tuple[int, int]]:
    """Um (dx, dy) por período de 1/hz, na ordem dos trechos."""
    if not 1 <= hz <= MAX_HZ:
        raise ValueError(f"taxa inválida: {hz}, esperado inteiro de 1 a {MAX_HZ} Hz")
    planned: list[tuple[int, int]] = []
    for segment in segments:
        planned.extend([(segment.dx, segment.dy)] * (segment.milliseconds * hz // 1000))
    return planned


def pack_report(dx: int, dy: int) -> bytes:
    """Eventos de um relatório; vazio quando o mouse está parado."""
    if dx == 0 and dy == 0:
        return b""
    events = [(EV_REL, REL_X, dx), (EV_REL, REL_Y, dy), (EV_SYN, 0, 0)]
    return b"".join(struct.pack(EVENT_FORMAT, 0, 0, *event) for event in events)


def create_device() -> tuple[int, str]:
    """Abre o uinput e devolve (fd, /dev/input/eventN)."""
    descriptor = os.open("/dev/uinput", os.O_WRONLY | os.O_NONBLOCK)
    fcntl.ioctl(descriptor, UI_SET_EVBIT, EV_REL)
    fcntl.ioctl(descriptor, UI_SET_RELBIT, REL_X)
    fcntl.ioctl(descriptor, UI_SET_RELBIT, REL_Y)
    setup = struct.pack("HHHH80sI", BUS_VIRTUAL, 0x1234, 0x5678, 1, DEVICE_NAME, 0)
    fcntl.ioctl(descriptor, UI_DEV_SETUP, setup)
    fcntl.ioctl(descriptor, UI_DEV_CREATE)
    raw_name = bytearray(64)
    fcntl.ioctl(descriptor, UI_GET_SYSNAME_64, raw_name)
    sysname = raw_name.rstrip(bytes(1)).decode()
    nodes = glob.glob(f"/sys/devices/virtual/input/{sysname}/event*")
    if len(nodes) != 1:
        raise OSError(f"nó de evento não encontrado para {sysname!r}: {nodes}, esperado 1 eventN")
    return descriptor, "/dev/input/" + os.path.basename(nodes[0])


def play(descriptor: int, planned: list[tuple[int, int]], hz: int) -> None:
    start = time.monotonic()
    for index, (dx, dy) in enumerate(planned):
        packed = pack_report(dx, dy)
        if packed:
            os.write(descriptor, packed)
        time.sleep(max(0.0, start + (index + 1) / hz - time.monotonic()))


def main(arguments: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-arquivo", required=True, help="recebe o caminho /dev/input/eventN")
    parser.add_argument("--hz", type=int, default=125, help="relatórios por segundo")
    parser.add_argument("trechos", nargs="+", help="<ms>:<dx>,<dy>")
    options = parser.parse_args(arguments)
    try:
        planned = reports([parse_segment(text) for text in options.trechos], options.hz)
    except ValueError as error:
        print(error, file=sys.stderr)
        return 2
    descriptor, node = create_device()
    try:
        with open(options.no_arquivo, "w", encoding="utf-8") as node_file:
            node_file.write(node + "\n")
        play(descriptor, planned, options.hz)
    finally:
        fcntl.ioctl(descriptor, UI_DEV_DESTROY)
        os.close(descriptor)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
