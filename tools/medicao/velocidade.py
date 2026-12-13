"""Lê a RDRAM do jogo de fora e mede o relógio do jogo por segundo real.

Chamado por velocidade.sh. Os endereços valem para o savestate da missão.
"""
import os
import re
import signal
import struct
import subprocess
import sys
import time

import numpy as np

RAM = 32 << 20

def code_samples(elf_path):
    """Trechos de 128 bytes espalhados pelos segmentos carregados."""
    out = []
    with open(elf_path, 'rb') as f:
        head = f.read(52)
        phoff, phentsize, phnum = struct.unpack_from('<I', head, 28)[0], *struct.unpack_from('<HH', head, 42)
        for i in range(phnum):
            f.seek(phoff + i * phentsize)
            kind, off, vaddr, _, filesz = struct.unpack('<5I', f.read(20))
            for step in range(0x100, filesz - 128, max(0x4000, filesz // 40)) if kind == 1 else ():
                f.seek(off + step)
                chunk = f.read(128)
                if len(set(chunk)) > 40:
                    out.append(((vaddr + step) & 0x1FFFFFF, chunk))
    if not out:
        raise ValueError(f'ELF sem PT_LOAD utilizável: {elf_path}')
    return out

def find_ram(pid, samples):
    with open(f'/proc/{pid}/maps') as maps, open(f'/proc/{pid}/mem', 'rb', 0) as mem:
        for line in maps:
            span, perms = line.split()[:2]
            lo, hi = (int(x, 16) for x in span.split('-'))
            if perms != 'rw-p' or not RAM <= hi - lo < (1 << 30):
                continue
            mem.seek(lo)
            blob = mem.read(hi - lo)
            for guest, sample in samples:
                at = blob.find(sample)
                if at >= guest and at - guest + RAM <= len(blob):
                    hits = sum(blob[at - guest + g:at - guest + g + 128] == c for g, c in samples)
                    if hits >= 3:
                        return lo + at - guest
    raise RuntimeError(f'RDRAM não encontrada: {len(samples)} amostras do ELF sem 3 acertos')

def set_target_fps(pid, base, fps):
    """Troca o alvo do limitador do jogo na RAM do processo (experimento)."""
    with open(f'/proc/{pid}/mem', 'r+b', 0) as mem:
        mem.seek(base + TARGET_FPS)
        old = struct.unpack('<i', mem.read(4))[0]
        if old != 30:
            raise RuntimeError(f'alvo em {TARGET_FPS:#x} é {old}, esperado 30')
        mem.seek(base + TARGET_FPS)
        mem.write(struct.pack('<i', fps))

# alvo de FPS que FUN_0054cc20 lê (o patch PAL equivalente é 0x6899C0)
TARGET_FPS = 0x6A1078

def snapshot(pid, base):
    with open(f'/proc/{pid}/mem', 'rb', 0) as mem:
        mem.seek(base)
        return time.monotonic(), mem.read(RAM)

def close_game(game, headless):
    """Fecha o jogo pelo caminho limpo: SIGTERM sem janela, hyprctl com ela."""
    if headless:
        game.send_signal(signal.SIGTERM)
    else:
        subprocess.run(['hyprctl', 'dispatch', f'hl.dsp.window.close({{ window = "pid:{game.pid}" }})'],
                       stdout=subprocess.DEVNULL, check=False)
    game.wait(timeout=60)

label, extra = sys.argv[1], dict(a.split('=', 1) for a in sys.argv[2:])
env = {**os.environ, **extra}
here = os.environ['MEDICAO_OUT']
log_path = f'{here}/speed_{label}.log'
with open(log_path, 'wb') as log:
    game = subprocess.Popen([env['RUNNER_BIN'], env['SOCOM_ELF']], env=env, cwd=env['REPO_DIR'], stdout=log, stderr=log)
try:
    time.sleep(30)
    base = find_ram(game.pid, code_samples(env['SOCOM_ELF']))
    if 'ALVO_FPS' in extra:
        set_target_fps(game.pid, base, int(extra['ALVO_FPS']))
        time.sleep(5)
    shots, fps_marks = [], []
    for _ in range(3):
        fps_marks.append(os.path.getsize(log_path))
        shots.append(snapshot(game.pid, base))
        time.sleep(12)
finally:
    close_game(game, headless='PS2X_HEADLESS' in env)

with open(log_path, 'rb') as f:
    f.seek(fps_marks[0])
    window = f.read(fps_marks[-1] - fps_marks[0])
# O campo do fim da linha: o `FPS:` do começo vira o do jogo quando
# PS2X_GUEST_FRAME_COUNTER está ligada.
fps = [float(v) for v in re.findall(rb'finish ([0-9.]+)/s', window)]
vblank = [float(v) for v in re.findall(rb'vblank ([0-9.]+)/s', window)]
# Janelas de 500 ms do log: o menor e o maior FPS que o jogo teve na medição.
game_fps = [float(v) for v in re.findall(rb'FPS: ([0-9.]+) game', window)]
# Achados em 2026-12-05. LIMITER sobe 1 por volta do loop principal;
# DT_SUM soma o dt dessas voltas. 0x7A3F88 e 0x769550 andam 2x por volta.
LIMITER, FRAME_DT, DT_SUM = 0x78CBD0, 0x78CBDC, 0x78CBE0

def value(ram, address, kind):
    return struct.unpack_from(kind, ram, address)[0]

(t0, first), (t2, last) = shots[0], shots[-1]
loops = value(last, LIMITER, '<I') - value(first, LIMITER, '<I')
if loops <= 0:
    raise RuntimeError(f'contador em {LIMITER:#x} andou {loops}, esperado > 0')
speed = (value(last, DT_SUM, '<f') - value(first, DT_SUM, '<f')) / (t2 - t0)
spread = f'min {min(game_fps):.2f}, max {max(game_fps):.2f}, ' if game_fps else ''
print(f'{label}: fps do jogo {loops / (t2 - t0):.2f}, {spread}velocidade {speed:.3f}x, '
      f'dt {1000 * value(last, FRAME_DT, "<f"):.2f} ms | FINISH/s {np.mean(fps):.2f}, '
      f'vblank {np.mean(vblank):.1f}/s ({len(fps)} amostras)')
