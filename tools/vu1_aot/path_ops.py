"""Decodes one VU0 pair into reads, writes and C++ for direct_path.py."""

import re
from dataclasses import dataclass, field

import disasm
from emit_cpp import D_BIT, E_BIT, I_BIT, M_BIT, T_BIT

LANES = "xyzw"
FMAC_LATENCY = 4
DIV_LATENCY = 7
# ADD/SUB/MUL/MADD/MINI/MAX: (vector intrinsic, needs ACC).
BINARY = {"ADD": ("_mm_add_ps({a}, {b})", False), "SUB": ("_mm_sub_ps({a}, {b})", False),
          "MUL": ("_mm_mul_ps({a}, {b})", False), "MINI": ("_mm_min_ps({a}, {b})", False),
          "MAX": ("_mm_max_ps({a}, {b})", False), "MADD": ("_mm_add_ps(in(acc_), _mm_mul_ps({a}, {b}))", True)}
EXACT_KIND = {"ADD": "Add", "SUB": "Sub", "MUL": "Mul", "MADD": "Madd"}


@dataclass
class Upper:
    """An FMAC-unit instruction; `target` is "acc_", "rN" or "" for vf0."""
    name: str = "NOP"
    sse: int = 0
    target: str = ""
    a: str = ""
    b: str = ""
    reads: list[tuple[int, int]] = field(default_factory=list)
    reads_acc: bool = False
    reads_q: bool = False
    vf_write: tuple[int, int] | None = None

    def value(self) -> str:
        if self.name in ("OPMULA", "OPMSUB"):
            product = f"_mm_mul_ps(yzx({self.a}), zxy({self.b}))"
            return product if self.name == "OPMULA" else f"_mm_sub_ps(in(acc_), {product})"
        if self.name == "FTOI4":
            return f"ftoi4({self.a})"
        return BINARY[self.name][0].format(a=self.a, b=self.b)

    def sets_flags(self) -> bool:
        return self.name not in ("NOP", "MINI", "MAX", "FTOI4")


@dataclass
class Lower:
    """Integer, move, divide, flag read or branch half of a pair."""
    name: str = "NOP"
    vf_reads: list[tuple[int, int]] = field(default_factory=list)
    vi_reads: list[int] = field(default_factory=list)
    vi_write: int = 0
    vf_write: tuple[int, int] | None = None
    capture: list[str] = field(default_factory=list)
    commit: list[str] = field(default_factory=list)
    condition: str = ""
    target: int = -1


def sse_mask(dest: str) -> int:
    return sum(1 << LANES.index(c) for c in dest)


def vf_value(register: int) -> str:
    return "vfZero()" if register == 0 else f"r{register}"


def _register(text: str) -> int:
    return int(re.sub(r"\D", "", text.split(".")[0]))


def decode_upper(word: int) -> Upper | None:
    text = disasm.upper_text(word)
    if text == "NOP":
        return Upper()
    match = re.match(r"^([A-Z0-9]+?)([a-z]?)\.([xyzw]+) (.*)$", text)
    if match is None:
        return None
    name, suffix, dest, rest = match.groups()
    operands = [p.strip() for p in rest.split(",")]
    sse = sse_mask(dest)
    if name == "FTOI4":
        ft, fs = _register(operands[0]), _register(operands[1])
        return Upper(name, sse, f"r{ft}" if ft else "", vf_value(fs), reads=[(fs, sse)],
                     vf_write=(ft, sse) if ft else None)
    if name not in BINARY and name not in ("MULA", "MADDA", "OPMULA", "OPMSUB"):
        return None
    base = {"MULA": "MUL", "MADDA": "MADD"}.get(name, name)
    fd = 0 if operands[0] == "ACC" else _register(operands[0])
    target = "acc_" if operands[0] == "ACC" else (f"r{fd}" if fd else "")
    fs = _register(operands[1])
    if name.startswith("OPM"):
        ft = _register(operands[2])
        return Upper(name, sse, target, vf_value(fs), vf_value(ft), [(fs, sse), (ft, 0x7)],
                     name == "OPMSUB", False, (fd, sse) if fd else None)
    a, reads = f"in({vf_value(fs)})", [(fs, sse)]
    b, reads_q = _second_operand(operands[2], suffix, sse, reads)
    return Upper(base, sse, target, a, b, reads, BINARY[base][1], reads_q, (fd, sse) if fd else None)


def _second_operand(text: str, suffix: str, sse: int, reads: list[tuple[int, int]]) -> tuple[str, bool]:
    if text == "I":
        return "splat(i_)", False
    if text == "Q":
        return "splat(q_)", True
    register = _register(text)
    if "." in text:
        lane = LANES.index(suffix)
        reads.append((register, 1 << lane))
        return f"lane<{lane}>({vf_value(register)})", False
    reads.append((register, sse))
    return f"in({vf_value(register)})", False


def _vi(register: int) -> str:
    return "0" if register == 0 else f"v{register}"


def _set_vi(register: int, value: str) -> Lower:
    return Lower(vi_write=register, commit=[f"v{register} = static_cast<int32_t>({value});"] if register else [])


def decode_lower(word: int, pc: int, serial: str) -> Lower | None:
    """`serial` keeps the temporaries of one pair apart from the others."""
    text = disasm.lower_text(word, pc)
    if text == "NOP" or word in (0, 0x8000033C):
        return Lower()
    name, _, rest = text.partition(" ")
    operands = [p.strip() for p in rest.split(",")] if rest else []
    if name in ("B", "IBEQ", "IBNE"):
        return _decode_branch(name, operands)
    if name == "WAITQ":
        return Lower(name)
    if name in ("IADDIU", "ISUB", "IAND", "MTIR"):
        return _decode_integer(name, operands, word)
    if name in ("FMAND", "FMOR"):
        target, source = _register(operands[0]), _register(operands[1])
        sign = "&" if name == "FMAND" else "|"
        out = _set_vi(target, f"MAC {sign} static_cast<uint16_t>({_vi(source)})")
        out.name, out.vi_reads = "FMAC_READ", [source]
        return out
    if name == "MR32.w":
        target, source = _register(operands[0]), _register(operands[1])
        return Lower("MR32", [(source, 0x1)], vf_write=(target, 0x8),
                     capture=[f"const __m128 lv{serial} = lane<0>({vf_value(source)});"],
                     commit=[f"r{target} = keep<0x8u>(r{target}, lv{serial});"])
    if name == "DIV":
        parts = [(_register(p), LANES.index(p.split(".")[1])) for p in operands[1:]]
        (fs, fsf), (ft, ftf) = parts
        return Lower("DIV", [(fs, 1 << fsf), (ft, 1 << ftf)],
                     capture=[f"const float quotient{serial} = divide(lane<{fsf}>({vf_value(fs)}), "
                              f"lane<{ftf}>({vf_value(ft)}));"],
                     commit=[f"q_ = quotient{serial};"])
    return None


def _decode_branch(name: str, operands: list[str]) -> Lower:
    target = int(operands[-1], 16)
    if name == "B":
        return Lower(name, target=target)
    left, right = _register(operands[0]), _register(operands[1])
    sign = "==" if name == "IBEQ" else "!="
    condition = f"static_cast<int16_t>({_vi(left)}) {sign} static_cast<int16_t>({_vi(right)})"
    return Lower(name, vi_reads=[left, right], condition=condition, target=target)


def _decode_integer(name: str, operands: list[str], word: int) -> Lower:
    target = _register(operands[0])
    if name == "IADDIU":
        source, imm = _register(operands[1]), int(operands[2], 0)
        out = _set_vi(target, f"static_cast<int16_t>(static_cast<uint16_t>({_vi(source)}) + {imm}u)")
        out.vi_reads = [source]
        return out
    if name == "MTIR":
        source, fsf = _register(operands[1]), (word >> 21) & 3
        out = _set_vi(target, f"laneLow16({vf_value(source)}, {fsf})")
        out.name, out.vf_reads = name, [(source, 1 << fsf)]
        return out
    left, right = _register(operands[1]), _register(operands[2])
    if name == "ISUB":
        out = _set_vi(target, f"static_cast<int16_t>({_vi(left)} - {_vi(right)})")
    else:
        out = _set_vi(target, f"static_cast<int16_t>(static_cast<uint16_t>({_vi(left)}) & "
                              f"static_cast<uint16_t>({_vi(right)}))")
    out.vi_reads = [left, right]
    return out


def unsupported_bits(upper: int) -> bool:
    return bool(upper & (M_BIT | D_BIT | T_BIT))


__all__ = ["Upper", "Lower", "decode_upper", "decode_lower", "unsupported_bits", "E_BIT", "I_BIT"]
