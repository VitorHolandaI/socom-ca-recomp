"""Mapa de custo da thread do VU1 a partir de um `perf script`.

uso: python3 -I mapa_vu1.py amostras.txt runner vu1_program.inc
amostras.txt vem de `perf script -F tid,ip,sym,dsoff`.
"""
import bisect
import collections
import re
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple

SAMPLE = re.compile(r"\s*(\d+)\s+[0-9a-f]+\s+(.*?)\s+\((.*)\+0x([0-9a-f]+)\)\s*$")
BLOCK_START = re.compile(r"\s*auto (bb_[0-9A-F]{4}) = \[\]")
# A primeira regra que casar vence: flags antes do interpretador.
KINDS = (
    ("flags e pipeline", (r"commitReadyPipelines|FmacFlag|classify|StickyBits|vu1flags|queueStore|"
                         r"queue(Vf|Vi|Acc)Write|advanceOneCycle|advanceTo")),
    ("envio (XGKICK/VIF/GIF)", r"Xgkick|Gif|Vif|GS::"),
    ("interpretador", (r"stepPair|execUpper|execLower|getDecodedInstructionPair|calculatePairReady|"
                      r"applyUnitReady|markPairWrites|VU1Interpreter::run\b|applyFmac|applyDest|decode")),
    ("blocos compilados", r"runCompiledPair|vu1lanes"),
)


class Sample(NamedTuple):
    tid: int
    symbol: str
    offset: int


def parse_samples(text: str, binary_name: str) -> list[Sample]:
    """Amostras que caem no runner; kernel e bibliotecas ficam de fora."""
    samples = []
    for line in text.splitlines():
        match = SAMPLE.match(line)
        if match and match[3].endswith(binary_name):
            samples.append(Sample(int(match[1]), match[2], int(match[4], 16)))
    return samples


def vu1_thread(samples: list[Sample]) -> list[Sample]:
    """A thread que mais roda código do VU1 é a do VU1."""
    hits = collections.Counter(s.tid for s in samples if "VU1Interpreter" in s.symbol)
    if not hits:
        raise ValueError(f"nenhuma amostra de VU1Interpreter em {len(samples)} amostras")
    tid = hits.most_common(1)[0][0]
    return [s for s in samples if s.tid == tid]


def kind_of(symbol: str) -> str:
    for name, pattern in KINDS:
        if re.search(pattern, symbol):
            return name
    return "resto"


def block_lines(inc_text: str) -> tuple[list[int], list[str]]:
    starts, names = [], []
    for number, line in enumerate(inc_text.splitlines(), 1):
        match = BLOCK_START.match(line)
        if match:
            starts.append(number)
            names.append(match[1])
    if not starts:
        raise ValueError("nenhum bloco 'auto bb_XXXX = []' no .inc")
    return starts, names


def block_at(line: int, starts: list[int], names: list[str]) -> str | None:
    at = bisect.bisect_right(starts, line) - 1
    return names[at] if at >= 0 else None


def inc_lines(binary: Path, offsets: list[int], inc_name: str) -> dict[int, int]:
    """offset -> linha do .inc de onde veio o código, quando veio dele."""
    # O segmento de código é mapeado 0x1000 acima da posição no arquivo.
    query = "\n".join(f"0x{offset + 0x1000:x}" for offset in offsets)
    out = subprocess.run(["addr2line", "-a", "-i", "-e", str(binary)], input=query,
                         capture_output=True, text=True, check=True).stdout
    found: dict[int, int] = {}
    current = -1
    for line in out.splitlines():
        if line.startswith("0x"):
            current = int(line, 16) - 0x1000
            continue
        path, _, number = line.split(" (")[0].rpartition(":")
        if path.endswith(inc_name) and number.isdigit():
            found.setdefault(current, int(number))
    return found


def report(samples: list[Sample], binary: Path, inc: Path) -> str:
    kinds = collections.Counter(kind_of(s.symbol) for s in samples)
    lines_of = inc_lines(binary, sorted({s.offset for s in samples}), inc.name)
    starts, names = block_lines(inc.read_text())
    blocks = collections.Counter(
        block_at(lines_of[s.offset], starts, names) for s in samples if s.offset in lines_of)
    functions = collections.Counter(re.split(r"[(<]", s.symbol)[0] for s in samples
                                    if kind_of(s.symbol) != "blocos compilados")
    total = len(samples)
    out = [f"thread do VU1: {total} amostras", "", "por tipo de trabalho:"]
    out += [f"  {100 * n / total:5.1f}%  {name}" for name, n in kinds.most_common()]
    out += ["", "funções auxiliares mais caras:"]
    out += [f"  {100 * n / total:5.1f}%  {name}" for name, n in functions.most_common(10)]
    inside = sum(blocks.values())
    out += ["", f"código dos blocos ({100 * inside / total:.1f}% da thread), os mais caros:"]
    out += [f"  {100 * n / total:5.1f}%  {name}" for name, n in blocks.most_common(15)]
    return "\n".join(out)


def main() -> None:
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    text, binary, inc = (Path(arg) for arg in sys.argv[1:])
    samples = vu1_thread(parse_samples(text.read_text(), binary.name))
    print(report(samples, binary, inc))


if __name__ == "__main__":
    main()
