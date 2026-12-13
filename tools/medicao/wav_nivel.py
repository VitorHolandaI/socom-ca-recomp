"""Mede o nível de um WAV gravado por PS2X_DUMP_AUDIO_WAV.

Diz por números se o jogo gerou som: pico, RMS, quanto do tempo não é
silêncio e quanto está estourado.
Uso: python3 -I wav_nivel.py ../../build/medicao/audio.wav [--exige-som]
"""

import array
import math
import sys
import wave
from typing import NamedTuple

SILENCE_PEAK = 64        # abaixo disso a janela conta como silêncio
CLIP_LEVEL = 32760
FULL_SCALE = 32768.0


class Window(NamedTuple):
    second: int
    peak: int
    rms: float


class Level(NamedTuple):
    seconds: float
    peak: int
    rms: float
    clipped: float           # fração das amostras no limite
    windows: list[Window]    # uma por segundo

    @property
    def sounding(self) -> list[Window]:
        return [w for w in self.windows if w.peak >= SILENCE_PEAK]


def read_samples(path: str) -> tuple[array.array, int, int]:
    """Amostras PCM16, taxa e canais; ValueError se o WAV não for PCM16."""
    try:
        with wave.open(path, "rb") as wav:
            width, rate, channels = wav.getsampwidth(), wav.getframerate(), wav.getnchannels()
            if width != 2:
                raise ValueError(f"WAV com {width * 8} bits em {path!r}, esperado PCM de 16 bits")
            samples = array.array("h")
            samples.frombytes(wav.readframes(wav.getnframes()))
    except (wave.Error, EOFError) as error:
        raise ValueError(f"{path!r} não é um WAV legível ({error}), esperado RIFF/WAVE PCM16") from error
    if sys.byteorder == "big":
        samples.byteswap()
    return samples, rate, channels


def rms(samples: array.array) -> float:
    return math.sqrt(sum(s * s for s in samples) / len(samples)) if samples else 0.0


def measure(samples: array.array, rate: int, channels: int) -> Level:
    """Nível do arquivo todo e de cada segundo."""
    step = rate * channels
    windows = []
    for start in range(0, len(samples), step):
        chunk = samples[start:start + step]
        windows.append(Window(start // step, max(map(abs, chunk)), rms(chunk)))
    clipped = sum(1 for s in samples if abs(s) >= CLIP_LEVEL)
    return Level(
        seconds=len(samples) / step if step else 0.0,
        peak=max((w.peak for w in windows), default=0),
        rms=rms(samples),
        clipped=clipped / len(samples) if samples else 0.0,
        windows=windows,
    )


def decibels(value: float) -> str:
    return f"{20 * math.log10(value / FULL_SCALE):6.1f} dBFS" if value > 0 else "  -inf dBFS"


def summary(level: Level) -> str:
    sounding = level.sounding
    lines = [
        f"duração          {level.seconds:8.1f} s",
        f"pico             {level.peak:8d}   {decibels(level.peak)}",
        f"RMS              {level.rms:8.1f}   {decibels(level.rms)}",
        f"segundos com som {len(sounding):8d}   de {len(level.windows)}",
        f"estourado        {level.clipped * 100:8.3f} %",
    ]
    if sounding:
        lines.append(f"primeiro som no segundo {sounding[0].second}, último no {sounding[-1].second}")
        loudest = max(sounding, key=lambda w: w.rms)
        lines.append(f"segundo mais alto: {loudest.second} (RMS {loudest.rms:.0f}, pico {loudest.peak})")
    return "\n".join(lines)


def main(arguments: list[str]) -> int:
    paths = [a for a in arguments if not a.startswith("--")]
    if len(paths) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    level = measure(*read_samples(paths[0]))
    print(summary(level))
    if "--exige-som" in arguments and not level.sounding:
        print("SILÊNCIO: nenhum segundo passou do limite", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
