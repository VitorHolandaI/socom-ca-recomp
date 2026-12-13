"""Troca PMULTH/PHMADH de um FUN_*.cpp gerado pelos macros do runtime.

O gerador antigo somava os oito produtos num acumulador só. A cópia vai para a
pasta de build; o arquivo gerado não é tocado.

Uso: rewrite_source(texto_do_FUN) -> texto corrigido
"""

import re

MENTION = re.compile(r"^\s*// 0x[0-9a-f]+: 0x[0-9a-f]+\s+(?:pmulth|phmadh)\b", re.MULTILINE)
BLOCK = re.compile(
    r"(?P<head>// 0x[0-9a-f]+: 0x(?P<word>[0-9a-f]+)\s+(?P<name>pmulth|phmadh)\b[^\n]*\n"
    r"[ \t]*ctx->pc = [^\n]*\n)"
    r"(?P<indent>[ \t]*)\{(?:(?!\n\s*//|\nlabel_).)*?SET_GPR_U64\(ctx, \d+, (?:result|acc)\); \}",
    re.DOTALL)


def macro_call(match: re.Match[str]) -> str:
    # Registradores saem da própria palavra da instrução (formato R do MIPS).
    word = int(match["word"], 16)
    rs, rt, rd = (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31
    return f"{match['head']}{match['indent']}PS2_{match['name'].upper()}(ctx, {rd}, {rs}, {rt});"


def rewrite_source(source: str) -> str:
    expected = len(MENTION.findall(source))
    rewritten, replaced = BLOCK.subn(macro_call, source)
    if replaced != expected or expected == 0:
        raise ValueError(f"reescrevi {replaced} de {expected} blocos pmulth/phmadh; "
                         "esperado o formato emitido pelo gerador antigo")
    return rewritten
