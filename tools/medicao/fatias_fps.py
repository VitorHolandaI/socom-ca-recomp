"""Percentual do tempo em cada faixa de FPS, lido do log do runner.

uso: fatias_fps.py <log> [marca]; com a marca, só conta o que vem depois dela.
"""
import re
import sys

# Cada linha [perf] do runner cobre meio segundo de jogo.
SAMPLE_SECONDS = 0.5
BANDS = ((55.0, '55 ou mais'), (50.0, '50 a 55'), (45.0, '45 a 50'), (40.0, '40 a 45'),
         (30.0, '30 a 40'), (0.0, 'menos de 30'))


def game_fps_samples(log: str, marker: str = '') -> list[float]:
    """FPS de cada amostra depois de `marker`. Ex.: game_fps_samples(texto)."""
    if marker:
        if marker not in log:
            raise ValueError(f"marca '{marker}' não está no log")
        log = log.split(marker, 1)[1]
    samples = [float(v) for v in re.findall(r'FPS: ([0-9.]+) game', log)]
    if not samples:
        raise ValueError("log sem amostras 'FPS: <n> game'; rode com PS2X_TRACE_FPS=1")
    return samples


def band_shares(samples: list[float]) -> list[tuple[str, float]]:
    """(faixa, % do tempo), da mais rápida para a mais lenta."""
    counts = {name: 0 for _, name in BANDS}
    for value in samples:
        counts[next(name for floor, name in BANDS if value >= floor)] += 1
    return [(name, 100.0 * counts[name] / len(samples)) for _, name in BANDS]


def report(samples: list[float]) -> str:
    seconds = len(samples) * SAMPLE_SECONDS
    ordered = sorted(samples)
    head = (f'{seconds / 60:.1f} min | médio {sum(samples) / len(samples):.1f} | '
            f'mediana {ordered[len(ordered) // 2]:.1f} | mínimo {ordered[0]:.1f} | máximo {ordered[-1]:.1f}')
    rows = [f'{name:>12}  {share:5.1f}%  {"#" * round(share / 2)}' for name, share in band_shares(samples)]
    return '\n'.join([head, *rows])


def main() -> None:
    with open(sys.argv[1], encoding='utf-8', errors='replace') as log:
        print(report(game_fps_samples(log.read(), sys.argv[2] if len(sys.argv) > 2 else '')))


if __name__ == '__main__':
    main()
