"""Testes de wav_nivel.py. Uso: python3 -m unittest test_wav_nivel"""

import array
import io
import math
import tempfile
import unittest
import wave
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

import wav_nivel

RATE = 48000


def stereo(seconds: float, amplitude: int) -> array.array:
    """Senoide de 440 Hz igual nos dois canais."""
    samples = array.array("h")
    for i in range(int(seconds * RATE)):
        value = int(amplitude * math.sin(2 * math.pi * 440 * i / RATE))
        samples.extend((value, value))
    return samples


def write_wav(folder: str, samples: array.array, width: int = 2) -> str:
    path = str(Path(folder) / "som.wav")
    with wave.open(path, "wb") as wav:
        wav.setnchannels(2)
        wav.setsampwidth(width)
        wav.setframerate(RATE)
        wav.writeframes(samples.tobytes())
    return path


class MeasureTest(unittest.TestCase):
    def test_silence_then_tone_is_found_by_second(self) -> None:
        samples = stereo(2, 0) + stereo(1, 8000)
        level = wav_nivel.measure(samples, RATE, 2)
        self.assertAlmostEqual(level.seconds, 3.0)
        self.assertEqual([w.second for w in level.sounding], [2])
        self.assertAlmostEqual(level.peak, 8000, delta=2)
        self.assertAlmostEqual(level.windows[2].rms, 8000 / math.sqrt(2), delta=5)
        self.assertEqual(level.clipped, 0.0)

    def test_clipping_is_a_fraction_of_the_samples(self) -> None:
        samples = array.array("h", [32767, -32768, 0, 0])
        self.assertAlmostEqual(wav_nivel.measure(samples, RATE, 2).clipped, 0.5)

    def test_empty_file_has_no_sound(self) -> None:
        level = wav_nivel.measure(array.array("h"), RATE, 2)
        self.assertEqual((level.peak, level.rms, level.sounding), (0, 0.0, []))


class FileTest(unittest.TestCase):
    def test_reads_what_was_written(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            samples, rate, channels = wav_nivel.read_samples(write_wav(folder, stereo(0.1, 1000)))
        self.assertEqual((rate, channels, len(samples)), (RATE, 2, 9600))

    def test_other_sample_widths_are_refused_with_the_width(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            path = write_wav(folder, array.array("b", [0, 0, 0, 0]), width=1)
            with self.assertRaisesRegex(ValueError, "8 bits.*16 bits"):
                wav_nivel.read_samples(path)

    def test_not_a_wav_names_the_file(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "lixo.wav"
            path.write_bytes(b"isto nao e um wav")
            with self.assertRaisesRegex(ValueError, "lixo.wav"):
                wav_nivel.read_samples(str(path))

    def test_exige_som_fails_on_silence_only(self) -> None:
        with tempfile.TemporaryDirectory() as folder, redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            silent = write_wav(folder, stereo(1, 0))
            self.assertEqual(wav_nivel.main([silent]), 0)
            self.assertEqual(wav_nivel.main([silent, "--exige-som"]), 1)
            loud = write_wav(folder, stereo(1, 5000))
            self.assertEqual(wav_nivel.main([loud, "--exige-som"]), 0)
            self.assertEqual(wav_nivel.main([]), 2)


if __name__ == "__main__":
    unittest.main()
