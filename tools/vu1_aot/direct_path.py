"""VU0 routines with flags, integers and forward branches, as plain C++.

Each path is walked at build time with the interpreter's stall rules, so the
FMAC a flag read sees is known before the program runs.
"""

import copy
import re
import struct
from dataclasses import dataclass, field

from path_ops import (DIV_LATENCY, E_BIT, EXACT_KIND, FMAC_LATENCY, I_BIT, Lower, Upper,
                      decode_lower, decode_upper, unsupported_bits)
from program_flow import read_pair

MAX_PAIRS = 400


class Refused(Exception):
    """The routine needs something the direct path cannot reproduce."""


@dataclass
class Node:
    """One pair on a path; a later flag read may add the MAC computation."""
    upper: Upper
    lower: Lower
    serial: int
    load_i: str = ""
    mac: bool = False
    mac_read: int = -1


@dataclass
class Timing:
    cycle: int = 0
    vf: dict[tuple[int, int], int] = field(default_factory=dict)
    vi: dict[int, int] = field(default_factory=dict)
    acc: dict[int, int] = field(default_factory=dict)
    q_ready: int = 0
    fmacs: list[tuple[int, Node]] = field(default_factory=list)
    # VI written by the previous pair: a branch would still see the old value.
    fresh_vi: int = 0


def _stall(state: Timing, node: Node) -> int:
    upper, lower = node.upper, node.lower
    ready = state.cycle
    for register, lanes in upper.reads + lower.vf_reads:
        ready = max([ready] + [state.vf.get((register, i), 0) for i in range(4) if lanes >> i & 1])
    for register in lower.vi_reads:
        ready = max(ready, state.vi.get(register, 0))
    if upper.reads_acc:
        ready = max([ready] + [state.acc.get(i, 0) for i in range(4) if upper.sse >> i & 1])
    if lower.name in ("DIV", "WAITQ"):
        ready = max(ready, state.q_ready)
    return ready


def _advance(state: Timing, node: Node) -> None:
    """Issues the pair: picks the MAC it reads, then records its writes."""
    upper, lower = node.upper, node.lower
    state.cycle = cycle = _stall(state, node)
    if lower.name == "FMAC_READ":
        visible = [n for issued, n in state.fmacs if issued + FMAC_LATENCY <= cycle]
        if not visible:
            raise Refused("MAC lido antes de qualquer FMAC da rotina ficar visível")
        visible[-1].mac = True
        node.mac_read = visible[-1].serial
    if upper.reads_q and cycle < state.q_ready:
        raise Refused("Q lido antes de a divisão terminar")
    if lower.name in ("IBEQ", "IBNE") and state.fresh_vi in lower.vi_reads and state.fresh_vi:
        raise Refused("desvio lê um VI escrito no par anterior")
    for write in (upper.vf_write, lower.vf_write):
        if write and write[0]:
            state.vf.update({(write[0], i): cycle + FMAC_LATENCY for i in range(4) if write[1] >> i & 1})
    if upper.target == "acc_":
        state.acc.update({i: cycle + 1 for i in range(4) if upper.sse >> i & 1})
    if upper.sets_flags():
        state.fmacs.append((cycle, node))
    if lower.vi_write:
        state.vi[lower.vi_write] = cycle + 1
    if lower.name == "DIV":
        state.q_ready = cycle + DIV_LATENCY
    state.fresh_vi = lower.vi_write
    state.cycle = cycle + 1


class _Walker:
    def __init__(self, code: bytes) -> None:
        self.code, self.count, self.registers = code, 0, set()
        self.vi_registers: set[int] = set()

    def node(self, pc: int, state: Timing) -> tuple[Node, bool]:
        if self.count >= MAX_PAIRS:
            raise Refused(f"mais de {MAX_PAIRS} pares a partir de 0x{pc:04X}")
        lower_word, upper_word = read_pair(self.code, pc)
        upper = decode_upper(upper_word & ~(E_BIT | I_BIT))
        lower = Lower() if upper_word & I_BIT else decode_lower(lower_word, pc, str(self.count))
        if upper is None or lower is None or unsupported_bits(upper_word):
            raise Refused(f"par não suportado em 0x{pc:04X}")
        node = Node(upper, lower, self.count)
        if upper_word & I_BIT:
            value = struct.unpack("<f", struct.pack("<I", lower_word))[0]
            node.load_i = f"i_ = immediate(0x{lower_word:08X}u); // {value:g}"
        self.count += 1
        _advance(state, node)
        self._note(upper, lower)
        return node, bool(upper_word & E_BIT)

    def _note(self, upper: Upper, lower: Lower) -> None:
        for register, _ in upper.reads + lower.vf_reads:
            self.registers.add(register)
        for write in (upper.vf_write, lower.vf_write):
            if write:
                self.registers.add(write[0])
        self.vi_registers.update(lower.vi_reads)
        self.vi_registers.add(lower.vi_write)

    def path(self, pc: int, state: Timing, written: tuple[set[int], set[int]]) -> list:
        """List of Node, ending in ("end", pc, written) or ("if", ...)."""
        out, mask = [], len(self.code) - 1
        while True:
            node, ends = self.node(pc, state)
            out.append(node)
            self._written(node, written)
            branch = node.lower
            if ends or branch.name in ("B", "IBEQ", "IBNE"):
                delay, again = self.node((pc + 8) & mask, state)
                if again or delay.lower.name in ("B", "IBEQ", "IBNE") or (ends and branch.target >= 0):
                    raise Refused(f"fim ou desvio no delay slot de 0x{pc:04X}")
                out.append(delay)
                self._written(delay, written)
            if ends:
                out.append(("end", (pc + 16) & mask, written))
                return out
            if branch.name == "B":
                pc = self._forward(pc, branch.target)
                continue
            if branch.name in ("IBEQ", "IBNE"):
                taken = self.path(self._forward(pc, branch.target), copy.copy(state).fork(),
                                  (set(written[0]), set(written[1])))
                other = self.path((pc + 16) & mask, state, written)
                out.append(("if", node.serial, taken, other))
                return out
            pc = (pc + 8) & mask

    @staticmethod
    def _forward(pc: int, target: int) -> int:
        if target <= pc:
            raise Refused(f"desvio para trás em 0x{pc:04X}")
        return target

    @staticmethod
    def _written(node: Node, written: tuple[set[int], set[int]]) -> None:
        for write in (node.upper.vf_write, node.lower.vf_write):
            if write and write[0]:
                written[0].add(write[0])
        if node.lower.vi_write:
            written[1].add(node.lower.vi_write)


def _fork(self: Timing) -> Timing:
    return Timing(self.cycle, dict(self.vf), dict(self.vi), dict(self.acc), self.q_ready,
                  list(self.fmacs), self.fresh_vi)


Timing.fork = _fork


def _upper_lines(node: Node) -> tuple[list[str], list[str]]:
    upper = node.upper
    if upper.name == "NOP":
        return [], []
    value = f"u{node.serial}"
    pre = [f"const __m128 {value} = {upper.value()};"]
    if upper.name in ("MADD", "OPMSUB"):
        pre.append(f"if (!safeSum({value}, acc_, 0x{upper.sse:X}u)) return false;")
    if node.mac:
        kind = EXACT_KIND.get(upper.name)
        if kind is None:
            raise Refused(f"flags de {upper.name} não são calculadas")
        acc = "in(acc_)" if kind == "Madd" else "vfZero()"
        pre.append(f"if (!exactMac<Exact::{kind}, 0x{upper.sse:X}u>(mac{node.serial}, {upper.a}, "
                   f"{upper.b}, {acc})) return false;")
    if not upper.target:
        return pre, []
    stored = value if upper.name == "FTOI4" else f"in({value})"
    return pre, [f"{upper.target} = keep<0x{upper.sse:X}u>({upper.target}, {stored});"]


def _node_lines(node: Node) -> list[str]:
    pre, post = _upper_lines(node)
    lower = node.lower
    commit = list(lower.commit)
    # Both halves writing one register: the upper one wins.
    if lower.vf_write and node.upper.vf_write and lower.vf_write[0] == node.upper.vf_write[0]:
        commit = []
    if lower.name == "FMAC_READ":
        commit = [line.replace("MAC", f"mac{node.mac_read}") for line in commit]
    condition = [f"const bool taken{node.serial} = {lower.condition};"] if lower.condition else []
    load = [node.load_i] if node.load_i else []
    return condition + lower.capture + pre + post + commit + load


def _render(items: list, depth: int) -> list[str]:
    pad, out = "    " * depth, []
    for item in items:
        if isinstance(item, Node):
            out.extend(pad + line for line in _node_lines(item))
        elif item[0] == "end":
            _, exit_pc, (vf, vi) = item
            out.extend(f"{pad}vf[{r}] = r{r};" for r in sorted(vf))
            out.extend(f"{pad}regs.vi[{r}] = static_cast<uint16_t>(v{r});" for r in sorted(vi))
            out.extend(pad + line for line in ("regs.acc = acc_;", "regs.q = q_;", "regs.i = i_;",
                                               f"regs.exitPc = 0x{exit_pc:04X}u;", "return true;"))
        else:
            _, serial, taken, other = item
            out.extend([f"{pad}if (taken{serial})", pad + "{", *_render(taken, depth + 1), pad + "}",
                        *_render(other, depth)])
    return out


def _flagged(items: list) -> list[int]:
    found = []
    for item in items:
        if isinstance(item, Node):
            found.extend([item.serial] if item.mac else [])
        elif item[0] == "if":
            found.extend(_flagged(item[2]) + _flagged(item[3]))
    return found


def path_function(name: str, code: bytes, entry: int) -> str | None:
    """C++ for the routine at `entry`, or None when it cannot be reproduced."""
    walker = _Walker(code)
    try:
        tree = walker.path(entry, Timing(), (set(), set()))
        body = _render(tree, 1)
    except Refused:
        return None
    vf = sorted(walker.registers - {0})
    used = {int(m) for line in body for m in re.findall(r"\bv(\d+)\b", line)}
    head = [f"__m128 r{r} = vf[{r}];" for r in vf]
    head += [f"int32_t v{r} = static_cast<int16_t>(regs.vi[{r}]);"
             for r in sorted((walker.vi_registers | used) - {0})]
    head += [f"uint32_t mac{n} = 0u;" for n in _flagged(tree)]
    head += ["__m128 acc_ = regs.acc;", "float q_ = regs.q;", "float i_ = regs.i;"]
    return (f"static bool {name}(vu0direct::Regs &regs)\n{{\n    using namespace vu0direct;\n"
            "    __m128 *const vf = regs.vf;\n" + "\n".join(["    " + h for h in head] + body) + "\n}\n")
