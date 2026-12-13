"""Recompila as unities do runner que ficaram velhas contra os headers atuais.

Os objetos em build/fast são reaproveitados no link do PGO; `STALE_SOURCES`
lista o que depende de um header que mudou desde aquele build.

Uso: rebuild_runner_units.py <build/fast> <repo> <pasta-de-saida>
Imprime uma linha "<unity relativa> <objeto novo>" por unity.
"""

import json
import re
import shlex
import subprocess
import sys
from collections.abc import Callable
from pathlib import Path

from rewrite_parallel_multiply import rewrite_source

PCH_HEADERS = ("ps2_runtime_macros.h", "ps2_runtime.h", "ps2_recompiled_functions.h",
               "ps2_recompiled_stubs.h", "ps2_syscalls.h", "ps2_stubs.h")
RUNTIME_INCLUDE = "/ps2xRuntime/include"
STALE_SOURCES = (
    # main cria o PS2Runtime na pilha: o objeto precisa do tamanho atual.
    "/src/main.cpp",
    # Leem PMFHL.LW (runtime/ps2_pmfhl.h): __muldi3 e a multiplicação em soft-float.
    "/FUN_001bd660_0x1bd660.cpp",
    "/FUN_001c0a08_0x1c0a08.cpp",
    "/FUN_001c15c8_0x1c15c8.cpp",
    # Distância acústica do reconhecedor de voz: PMFHL.SH, PMULTH e PHMADH.
    "/FUN_00672a08_0x672a08.cpp",
)
# Fontes cujo texto gerado está errado: compila uma cópia corrigida.
REWRITTEN_SOURCES: dict[str, Callable[[str], str]] = {"/FUN_00672a08_0x672a08.cpp": rewrite_source}


def find_stale_unities(runner_dir: Path, sources: tuple[str, ...]) -> list[Path]:
    """Unities do ps2EntryRunner que incluem algum de `sources`, sem repetir."""
    unity_dir = runner_dir / "CMakeFiles" / "ps2EntryRunner.dir" / "Unity"
    texts = {unity: unity.read_text() for unity in sorted(unity_dir.glob("unity_*_cxx.cxx"))}
    missing = [name for name in sources if not any(f'{name}"' in text for text in texts.values())]
    if missing:
        raise FileNotFoundError(f"nenhuma unity em '{unity_dir}' inclui {missing}")
    return [unity for unity, text in texts.items() if any(f'{name}"' in text for name in sources)]


def rewrite_compile_args(args: list[str], repo: str, plain_pch: str, output: str) -> list[str]:
    """Mesmo comando, com os headers de `repo` na frente e sem o PCH antigo."""
    rewritten: list[str] = []
    index = 0
    while index < len(args):
        arg = args[index]
        if arg == "-include" and "cmake_pch" in args[index + 1]:
            rewritten += ["-include", plain_pch]
            index += 2
        elif arg == "-o":
            rewritten += ["-o", output]
            index += 2
        elif arg == "-Winvalid-pch":
            index += 1
        elif arg.startswith("-I") and arg.endswith(RUNTIME_INCLUDE):
            # O include antigo fica atrás: os headers gerados só existem lá.
            rewritten += [f"-I{repo}{RUNTIME_INCLUDE}", arg]
            index += 1
        else:
            rewritten.append(arg)
            index += 1
    return rewritten


def find_compile_entry(commands: list[dict[str, str]], unity: Path) -> dict[str, str]:
    """Entrada de `unity`; compara caminhos resolvidos (build pode ser symlink)."""
    wanted = unity.resolve()
    for entry in commands:
        if Path(entry["file"]).resolve() == wanted:
            return entry
    raise LookupError(f"'{unity}' não está no compile_commands.json "
                      f"({len(commands)} entradas, esperado o caminho da unity do runner)")


def redirect_rewritten_sources(unity: Path, out_dir: Path,
                               rewrites: dict[str, Callable[[str], str]]) -> Path:
    """Cópia da unity que inclui as fontes reescritas, ou a própria unity."""
    text = unity.read_text()
    original = text
    for suffix, rewrite in rewrites.items():
        found = re.search(f'#include "([^"\n]*{re.escape(suffix)})"', text)
        if not found:
            continue
        copy = out_dir / Path(suffix).name
        copy.write_text(rewrite(Path(found[1]).read_text()))
        text = text.replace(found[1], str(copy))
    if text == original:
        return unity
    redirected = out_dir / unity.name
    redirected.write_text(text)
    return redirected


def compile_unity(entry: dict[str, str], unity: Path, repo: str, output: str) -> None:
    plain_pch = f"{output}.pch.hxx"
    Path(plain_pch).write_text("".join(f'#include "{name}"\n' for name in PCH_HEADERS))
    args = rewrite_compile_args(shlex.split(entry["command"]), repo, plain_pch, output)
    args = [str(unity) if arg == entry["file"] else arg for arg in args]
    if str(unity) not in args:
        raise LookupError(f"comando de '{entry['file']}' não cita a própria unity: {args[-3:]}")
    result = subprocess.run(args, cwd=entry["directory"], check=False)
    if result.returncode != 0:
        raise RuntimeError(f"compilação de '{entry['file']}' falhou com código {result.returncode}")


def main(argv: list[str]) -> int:
    if len(argv) != 4:
        raise SystemExit(f"uso: {argv[0]} <build/fast> <repo> <pasta-de-saida>; recebido {argv[1:]}")
    # Absolutos: o compilador roda na pasta do build, não nesta.
    fast_build, repo, out_dir = (Path(arg).resolve() for arg in argv[1:])
    commands = json.loads((fast_build / "compile_commands.json").read_text())
    runner_dir = fast_build / "ps2xRuntime"
    for unity in find_stale_unities(runner_dir, STALE_SOURCES):
        output = out_dir / f"runner_{unity.stem}.o"
        compiled = redirect_rewritten_sources(unity, out_dir, REWRITTEN_SOURCES)
        compile_unity(find_compile_entry(commands, unity), compiled, str(repo), str(output))
        print(unity.relative_to(runner_dir), output)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
