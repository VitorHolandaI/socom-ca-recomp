"""Agrupa as amostras de um perf.data por thread e por parte do emulador.

Lê o que perf_threads.sh gravou e separa jogo, VU, VIF/GIF, GS e runtime.
Uso: python3 -I perf_familias.py ../../build/medicao/perf_tiro_on.data
"""

import re
import subprocess
import sys
from collections import Counter
from typing import NamedTuple

FAMILIES: list[tuple[str, str]] = [
    ("jogo (FUN_*)", r"^(FUN|entry)_[0-9a-f]{8}_"),
    ("VU", r"VU1Interpreter|vu1flags|vu1clip|vu1lanes|copyVu0"),
    ("VIF/GIF", r"[Vv]if1|GifArbiter|submitGif"),
    ("GS", r"^GS|gsHash|GSMem|GSGl|GSCpu|GSFront|GS::"),
    ("runtime EE", r"PS2Runtime|PS2Memory|EeScheduler|ps2x::iop"),
]
SAMPLE_LINE = re.compile(r"\s*[\d.]+%\s+(\d+)\s+(\S+)\s+\[\.\]\s+(.*)")


class Sample(NamedTuple):
    hits: int
    thread: str
    symbol: str


def family(symbol: str) -> str:
    """Parte do emulador a que o símbolo pertence; 'outros' quando nenhuma."""
    for name, pattern in FAMILIES:
        if re.search(pattern, symbol):
            return name
    return "outros"


def parse_report(text: str) -> list[Sample]:
    """Amostras de um `perf report --sort pid,symbol -n --stdio`."""
    samples = [Sample(int(m[1]), m[2], m[3].strip())
               for m in map(SAMPLE_LINE.match, text.splitlines()) if m]
    if not samples:
        raise ValueError(f"relatório sem amostras: '{text[:60]}', esperado a saída de "
                         "'perf report --sort pid,symbol -n --stdio'")
    return samples


def summary(samples: list[Sample]) -> str:
    """Uma linha por thread, da mais pesada para a mais leve, e suas famílias."""
    total = sum(sample.hits for sample in samples)
    threads: Counter[str] = Counter()
    families: Counter[tuple[str, str]] = Counter()
    for sample in samples:
        threads[sample.thread] += sample.hits
        families[(sample.thread, family(sample.symbol))] += sample.hits
    lines = [f"total {total} amostras"]
    for thread, count in threads.most_common():
        lines.append(f"{thread}: {count} ({100 * count / total:.1f}%)")
        lines.extend(f"    {name}: {n} ({100 * n / total:.1f}%)"
                     for (owner, name), n in families.most_common() if owner == thread)
    return "\n".join(lines)


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    report = subprocess.run(["perf", "report", "-i", sys.argv[1], "--sort", "pid,symbol", "-n", "--stdio"],
                            capture_output=True, text=True, check=True).stdout
    print(summary(parse_report(report)))


if __name__ == "__main__":
    main()
