"""VU0 routines that are pure vector math, as plain C++ on the EE registers."""

from emit_cpp import E_BIT, I_BIT, M_BIT, D_BIT, T_BIT
from generate import code_hash
from direct_path import path_function
from program_flow import read_pair

NOP_LOWERS = (0, 0x8000033C)
MAX_PAIRS = 64
BRANCH_OP = 0x20
# Upper opcode groups; special (op >= 0x3C) writes ACC instead of vf[fd].
BROADCAST = {0x00: "add", 0x04: "sub", 0x08: "madd", 0x0C: "msub", 0x18: "mul"}
VECTOR = {0x28: "add", 0x29: "madd", 0x2A: "mul", 0x2C: "sub", 0x2D: "msub", 0x2E: "opmsub"}


def _decode(word: int) -> tuple[str, int, int] | None:
    """(kind, broadcast lane or -1, destination register; -1 is ACC)."""
    op = word & 0x3F
    fd = (word >> 6) & 0x1F
    if op >= 0x3C:
        special = (word & 3) | ((word >> 4) & 0x7C)
        if special in (0x2F, 0x30):
            return "nop", -1, 0
        if special == 0x2E:
            return "opmula", -1, -1
        op, fd = special, -1
    if op in VECTOR:
        return VECTOR[op], -1, fd
    if op & ~3 in BROADCAST:
        return BROADCAST[op & ~3], op & 3, fd
    return None


def _routine_words(code: bytes, entry: int) -> tuple[list[int], int] | None:
    """(upper words in order, exit pc), following one leading B; None if not pure."""
    pc, words, mask = entry, [], len(code) - 1
    lower, word = read_pair(code, pc)
    if lower >> 25 == BRANCH_OP and word == 0x2FF:
        delay_lower, delay_upper = read_pair(code, pc + 8)
        if delay_lower not in NOP_LOWERS or delay_upper != 0x2FF:
            return None
        offset = lower & 0x7FF
        pc = (pc + 8 + (offset - 0x800 if offset & 0x400 else offset) * 8) & mask
    ending = False
    for _ in range(MAX_PAIRS):
        lower, word = read_pair(code, pc)
        if lower not in NOP_LOWERS or word & (I_BIT | M_BIT | D_BIT | T_BIT):
            return None
        if _decode(word) is None or (ending and word & E_BIT):
            return None
        words.append(word)
        pc = (pc + 8) & mask
        if ending:
            return words, pc
        ending = bool(word & E_BIT)
    return None


def _operand(register: int, lane: int = -1) -> str:
    if register == 0:
        source = "vfZero()"
    else:
        source = f"r{register}"
    return f"in({source})" if lane < 0 else f"lane<{lane}>({source})"


def _statement(word: int) -> list[str]:
    kind, bc, fd = _decode(word)
    dest = (word >> 21) & 0xF
    sse = sum(1 << i for i in range(4) if dest & (8 >> i))
    if kind == "nop" or not sse or fd == 0:
        return []
    ft, fs = (word >> 16) & 0x1F, (word >> 11) & 0x1F
    target = "acc_" if fd < 0 else f"r{fd}"
    if kind.startswith("opm"):
        product = f"_mm_mul_ps(yzx({_operand(fs)}), zxy({_operand(ft)}))"
        value = product if kind == "opmula" else f"_mm_sub_ps(in(acc_), {product})"
    else:
        second = _operand(ft, bc)
        product = f"_mm_mul_ps({_operand(fs)}, {second})"
        value = {"add": f"_mm_add_ps({_operand(fs)}, {second})", "sub": f"_mm_sub_ps({_operand(fs)}, {second})",
                 "mul": product, "madd": f"_mm_add_ps(in(acc_), {product})",
                 "msub": f"_mm_sub_ps(in(acc_), {product})"}[kind]
    guard = [f"    if (!safeSum(v, acc_, 0x{sse:X}u)) return false;"] if kind in ("madd", "msub", "opmsub") else []
    return ["{", f"    const __m128 v = {value};", *guard, f"    {target} = keep<0x{sse:X}>({target}, in(v));", "}"]


def _function(name: str, words: list[int], exit_pc: int) -> str:
    used = sorted({r for w in words for r in ((w >> 16) & 0x1F, (w >> 11) & 0x1F, (w >> 6) & 0x1F)} - {0})
    written = sorted({d[2] for d in map(_decode, words) if d[0] != "nop" and d[2] > 0})
    # Guards return before any write, so a refusal leaves the registers untouched.
    body = [f"__m128 r{r} = vf[{r}];" for r in used]
    body.append("__m128 acc_ = regs.acc;")
    for word in words:
        body.extend(_statement(word))
    body.extend(f"vf[{r}] = r{r};" for r in written)
    body.extend(["regs.acc = acc_;", f"regs.exitPc = 0x{exit_pc:04X}u;", "return true;"])
    return (f"static bool {name}(vu0direct::Regs &regs)\n{{\n"
            "    using namespace vu0direct;\n    __m128 *const vf = regs.vf;\n" + "\n".join("    " + line for line in body) + "\n}\n")


def render_direct(blobs: list[tuple[bytes, list[int]]]) -> str:
    """Functions plus vu0RunDirect(); an empty list renders only the dispatcher."""
    functions, cases = [], []
    for code, entries in blobs:
        digest = code_hash(code)
        lines = []
        for entry in sorted(set(entries)):
            name = f"vu0Direct_{digest:016X}_{entry:04X}"
            routine = _routine_words(code, entry)
            # Pure vector routines keep the shorter form; the rest walks paths.
            text = _function(name, *routine) if routine else path_function(name, code, entry)
            if text is None:
                continue
            functions.append(text)
            lines.append(f"        case 0x{entry:04X}u: return {name}(regs);\n")
        if lines:
            cases.append(f"    if (codeHash == 0x{digest:016X}ull)\n        switch (startPC)\n        {{\n"
                         + "".join(lines) + "        default: return false;\n        }\n")
    return ("\n".join(functions)
            + "\nbool vu0RunDirect(uint64_t codeHash, uint32_t startPC, vu0direct::Regs &regs)\n{\n"
            + "    (void)codeHash; (void)startPC; (void)regs;\n"
            + "".join(cases) + "    return false;\n}\n")
