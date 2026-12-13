"""Resume as linhas de velocidade.py em mediana por configuração.

Chamado por pares.sh, que manda as linhas pela entrada padrão.
Uso: pares.sh 6 off:"" on:"PS2X_VU1_GPU_CLIP=1"
"""

import re
import statistics
import sys
from collections.abc import Iterable

RUN_LINE = re.compile(r"^(?P<label>.+)_\d+: fps do jogo (?P<fps>[0-9.]+),")


def parse_runs(lines: Iterable[str]) -> dict[str, list[float]]:
    """FPS de cada rodada, agrupado pelo rótulo sem o número da rodada."""
    runs: dict[str, list[float]] = {}
    for line in lines:
        text = line.strip()
        if not text:
            continue
        match = RUN_LINE.match(text)
        if match is None:
            raise ValueError(f"linha sem medição: '{text}', esperado '<rotulo>_<n>: fps do jogo <fps>, ...'")
        runs.setdefault(match["label"], []).append(float(match["fps"]))
    return runs


RANGE_LINE = re.compile(r"^(?P<label>.+)_\d+: fps do jogo [0-9.]+, min (?P<low>[0-9.]+), max (?P<high>[0-9.]+),")


def parse_ranges(lines: Iterable[str]) -> dict[str, list[tuple[float, float]]]:
    """(menor, maior) FPS visto dentro de cada rodada; linhas antigas não têm."""
    ranges: dict[str, list[tuple[float, float]]] = {}
    for line in lines:
        match = RANGE_LINE.match(line.strip())
        if match is not None:
            ranges.setdefault(match["label"], []).append((float(match["low"]), float(match["high"])))
    return ranges


def summary(runs: dict[str, list[float]], ranges: dict[str, list[tuple[float, float]]] | None = None) -> str:
    """Uma linha por configuração, na ordem em que apareceram."""
    ranges = ranges or {}
    out = []
    for label, fps in runs.items():
        if label not in ranges:
            out.append(f"{label}: mediana {statistics.median(fps):.2f} "
                       f"(min {min(fps):.2f}, max {max(fps):.2f}, {len(fps)} rodadas)")
            continue
        low = min(pair[0] for pair in ranges[label])
        high = max(pair[1] for pair in ranges[label])
        out.append(f"{label}: mediana {statistics.median(fps):.2f} "
                   f"(rodadas {min(fps):.2f} a {max(fps):.2f}, {len(fps)} rodadas) "
                   f"| dentro das rodadas: min {low:.2f}, max {high:.2f}")
    return "\n".join(out)


if __name__ == "__main__":
    text = sys.stdin.read().splitlines()
    print(summary(parse_runs(text), parse_ranges(text)))
