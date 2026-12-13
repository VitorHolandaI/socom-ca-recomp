"""Desmonta microcódigo do VU, um par (lower, upper) por linha.

uso: python3 disasm.py <blob.bin> --command 10      # um comando do SOCOM CA
     python3 disasm.py <blob.bin> --range 0970 0A90
A tabela de instruções espelha ps2xRuntime/src/lib/vu/ps2_vu1_{upper,lower}.cpp.
"""
import argparse
import struct
from pathlib import Path

from emit_cpp import E_BIT, I_BIT
from program_flow import CODE_SIZE, read_pair

# SOCOM CA 0c72f450579ee02c: o comando N salta para esta base + 8N.
COMMAND_TABLE = 0x1798
BC = "xyzw"
BC_GROUPS = ("ADD", "SUB", "MADD", "MSUB", "MAX", "MINI", "MUL")
UPPER_TAIL = ("MULq", "MAXi", "MULi", "MINIi", "ADDq", "MADDq", "ADDi", "MADDi", "SUBq", "MSUBq",
              "SUBi", "MSUBi", "ADD", "MADD", "MUL", "MAX", "SUB", "MSUB", "OPMSUB", "MINI")
ACC_TAIL = ("MULAq", "ABS", "MULAi", "CLIP", "ADDAq", "MADDAq", "ADDAi", "MADDAi", "SUBAq",
            "MSUBAq", "SUBAi", "MSUBAi", "ADDA", "MADDA", "MULA", None, "SUBA", "MSUBA", "OPMULA")
CONVERSIONS = ("ITOF0", "ITOF4", "ITOF12", "ITOF15", "FTOI0", "FTOI4", "FTOI12", "FTOI15")
FLAG_OPS = {0x10: "FCEQ", 0x11: "FCSET", 0x12: "FCAND", 0x13: "FCOR", 0x14: "FSEQ", 0x15: "FSSET",
            0x16: "FSAND", 0x17: "FSOR", 0x1C: "FCGET"}
MAC_OPS = {0x18: "FMEQ", 0x1A: "FMAND", 0x1B: "FMOR"}
BRANCHES = {0x28: "IBEQ", 0x29: "IBNE", 0x2C: "IBLTZ", 0x2D: "IBGTZ", 0x2E: "IBLEZ", 0x2F: "IBGEZ"}
EFU = {0x70: "ESADD", 0x71: "ERSADD", 0x72: "ELENG", 0x73: "ERLENG", 0x74: "EATANxy",
       0x75: "EATANxz", 0x76: "ESUM", 0x77: "ERSQRT", 0x78: "ESQRT", 0x79: "ESIN",
       0x7A: "ERCPR", 0x7C: "EATAN", 0x7D: "EEXP"}


def _dest(word: int) -> str:
    return "".join(lane for bit, lane in zip((8, 4, 2, 1), BC) if (word >> 21) & bit)


def _fields(word: int) -> tuple[int, int, int]:
    """(ft, fs, fd) de 5 bits."""
    return (word >> 16) & 0x1F, (word >> 11) & 0x1F, (word >> 6) & 0x1F


def _signed(value: int, bits: int) -> int:
    return value - (1 << bits) if value & (1 << (bits - 1)) else value


def _special_upper(word: int) -> str:
    ft, fs, _ = _fields(word)
    dest, op = _dest(word), (word & 3) | ((word >> 4) & 0x7C)
    if op < 0x10:
        name = ("ADDA", "SUBA", "MADDA", "MSUBA")[op >> 2]
        return f"{name}{BC[op & 3]}.{dest} ACC, vf{fs}, vf{ft}.{BC[op & 3]}"
    if op < 0x18:
        return f"{CONVERSIONS[op - 0x10]}.{dest} vf{ft}, vf{fs}"
    if op < 0x1C:
        return f"MULA{BC[op & 3]}.{dest} ACC, vf{fs}, vf{ft}.{BC[op & 3]}"
    if op in (0x2F, 0x30):
        return "NOP"
    name = ACC_TAIL[op - 0x1C] if op - 0x1C < len(ACC_TAIL) else None
    if name is None:
        return f"?upper 0x{word:08X}"
    if name == "ABS":
        return f"ABS.{dest} vf{ft}, vf{fs}"
    if name == "CLIP":
        return f"CLIPw.xyz vf{fs}, vf{ft}.w"
    source = "Q" if name.endswith("q") else "I" if name.endswith("i") else f"vf{ft}"
    return f"{name}.{dest} ACC, vf{fs}, {source}"


def upper_text(word: int) -> str:
    ft, fs, fd = _fields(word)
    dest, op = _dest(word), word & 0x3F
    if op >= 0x3C:
        return _special_upper(word)
    if op < 0x1C:
        return f"{BC_GROUPS[op >> 2]}{BC[op & 3]}.{dest} vf{fd}, vf{fs}, vf{ft}.{BC[op & 3]}"
    if op >= 0x30:
        return f"?upper 0x{word:08X}"
    name = UPPER_TAIL[op - 0x1C]
    source = "Q" if name.endswith("q") else "I" if name.endswith("i") else f"vf{ft}"
    return f"{name}.{dest} vf{fd}, vf{fs}, {source}"


def _special_lower(word: int) -> str:
    ft, fs, _ = _fields(word)
    it, vi_s, dest = ft & 0xF, fs & 0xF, _dest(word)
    op = (word & 3) | ((word >> 4) & 0x7C)
    fsf, ftf = BC[(word >> 21) & 3], BC[(word >> 23) & 3]
    table = {
        0x30: f"MOVE.{dest} vf{ft}, vf{fs}", 0x31: f"MR32.{dest} vf{ft}, vf{fs}",
        0x34: f"LQI.{dest} vf{ft}, (vi{vi_s}++)", 0x35: f"SQI.{dest} vf{fs}, (vi{it}++)",
        0x36: f"LQD.{dest} vf{ft}, (--vi{vi_s})", 0x37: f"SQD.{dest} vf{fs}, (--vi{it})",
        0x38: f"DIV Q, vf{fs}.{fsf}, vf{ft}.{ftf}", 0x39: f"SQRT Q, vf{ft}.{ftf}",
        0x3A: f"RSQRT Q, vf{fs}.{fsf}, vf{ft}.{ftf}", 0x3B: "WAITQ",
        0x3C: f"MTIR vi{it}, vf{fs}.{fsf}", 0x3D: f"MFIR.{dest} vf{ft}, vi{vi_s}",
        0x3E: f"ILWR.{dest} vi{it}, (vi{vi_s})", 0x3F: f"ISWR.{dest} vi{it}, (vi{vi_s})",
        0x64: f"MFP.{dest} vf{ft}, P", 0x68: f"XTOP vi{it}", 0x69: f"XITOP vi{it}",
        0x6C: f"XGKICK vi{vi_s}", 0x7B: "WAITP",
    }
    if op in EFU:
        return f"{EFU[op]} P, vf{fs}"
    return table.get(op, f"?lower 0x{word:08X}")


def _integer_lower(word: int) -> str:
    ft, fs, fd = _fields(word)
    it, vi_s, vi_d, funct = ft & 0xF, fs & 0xF, fd & 0xF, word & 0x3F
    if funct >= 0x3C:
        return _special_lower(word)
    if funct == 0x32:
        return f"IADDI vi{it}, vi{vi_s}, {_signed(fd, 5)}"
    name = {0x30: "IADD", 0x31: "ISUB", 0x34: "IAND", 0x35: "IOR"}.get(funct)
    return f"{name} vi{vi_d}, vi{vi_s}, vi{it}" if name else f"?lower 0x{word:08X}"


def _memory_lower(word: int, op: int) -> str:
    ft, fs, _ = _fields(word)
    it, vi_s, dest = ft & 0xF, fs & 0xF, _dest(word)
    imm = _signed(word & 0x7FF, 11)
    if op == 0x00:
        return f"LQ.{dest} vf{ft}, {imm}(vi{vi_s})"
    if op == 0x01:
        return f"SQ.{dest} vf{fs}, {imm}(vi{it})"
    return f"{'ILW' if op == 0x04 else 'ISW'}.{dest} vi{it}, {imm}(vi{vi_s})"


def lower_text(word: int, pc: int) -> str:
    if word in (0, 0x8000033C):
        return "NOP"
    ft, fs, _ = _fields(word)
    it, vi_s, op = ft & 0xF, fs & 0xF, word >> 25
    target = (pc + 8 + _signed(word & 0x7FF, 11) * 8) & (CODE_SIZE - 1)
    if op in (0x00, 0x01, 0x04, 0x05):
        return _memory_lower(word, op)
    if op in (0x08, 0x09):
        imm = (word & 0x7FF) | ((word >> 10) & 0x7800)
        return f"{'IADDIU' if op == 0x08 else 'ISUBIU'} vi{it}, vi{vi_s}, {_signed(imm, 16)}"
    if op in MAC_OPS:
        return f"{MAC_OPS[op]} vi{it}, vi{vi_s}"
    if op in FLAG_OPS:
        return f"{FLAG_OPS[op]} vi{it}, 0x{word & 0xFFFFFF:X}"
    if op == 0x20:
        return f"B 0x{target:04X}"
    if op == 0x21:
        return f"BAL vi{it}, 0x{target:04X}"
    if op in (0x24, 0x25):
        return f"JR vi{vi_s}" if op == 0x24 else f"JALR vi{it}, vi{vi_s}"
    if op in BRANCHES:
        regs = f"vi{it}, vi{vi_s}" if op in (0x28, 0x29) else f"vi{vi_s}"
        return f"{BRANCHES[op]} {regs}, 0x{target:04X}"
    if op == 0x40:
        return _integer_lower(word)
    return f"?lower 0x{word:08X}"


def pair_text(code: bytes, pc: int) -> str:
    lower, upper = read_pair(code, pc)
    if upper & I_BIT:
        low = f"LOI {struct.unpack('<f', struct.pack('<I', lower))[0]:g}"
    else:
        low = lower_text(lower, pc)
    end = "  [E]" if upper & E_BIT else ""
    return f"{pc:04X}  {upper_text(upper):<36} {low}{end}"


def command_target(code: bytes, command: int) -> int:
    entry = COMMAND_TABLE + 8 * command
    lower, _ = read_pair(code, entry)
    if lower >> 25 != 0x20:
        raise ValueError(f"comando {command}: par em 0x{entry:04X} não é um B (0x{lower:08X})")
    return (entry + 8 + _signed(lower & 0x7FF, 11) * 8) & (CODE_SIZE - 1)


def straight_end(code: bytes, start: int, limit: int = 256) -> int:
    """Pc depois do delay slot do primeiro salto incondicional ou fim."""
    for pc in range(start, start + 8 * limit, 8):
        lower, upper = read_pair(code, pc)
        if upper & E_BIT or (not upper & I_BIT and lower >> 25 in (0x20, 0x24)):
            return pc + 16
    return start + 8 * limit


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("blob", type=Path)
    which = parser.add_mutually_exclusive_group(required=True)
    which.add_argument("--command", type=int, nargs="+", help="números da tabela do SOCOM CA")
    which.add_argument("--range", nargs=2, metavar=("INICIO", "FIM"), help="endereços em hexa")
    args = parser.parse_args()
    code = args.blob.read_bytes()
    if len(code) != CODE_SIZE:
        raise ValueError(f"blob com {len(code)} bytes, esperado {CODE_SIZE}: {args.blob}")
    spans = [(int(args.range[0], 16), int(args.range[1], 16))] if args.range else []
    for command in args.command or []:
        start = command_target(code, command)
        spans.append((start, straight_end(code, start)))
        print(f"-- op{command} em 0x{start:04X}")
    for start, end in spans:
        for pc in range(start, end, 8):
            print(pair_text(code, pc))


if __name__ == "__main__":
    main()
