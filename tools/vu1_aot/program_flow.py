"""Control flow of a VU1 microprogram blob, shared by the generator passes."""

import struct

from emit_cpp import E_BIT, I_BIT

CODE_SIZE = 0x4000
JUMP_LINK = 0x21
JUMP_REGISTER = (0x24, 0x25)
DIRECT = (0x20, JUMP_LINK)
CONDITIONAL = (0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F)
BRANCH_OPS = (*DIRECT, *JUMP_REGISTER, *CONDITIONAL)
NOP_LOWER = 0x8000033C


def read_pair(code: bytes, pc: int) -> tuple[int, int]:
    return struct.unpack_from("<II", code, pc)


def lower_opcode(code: bytes, pc: int) -> int | None:
    lower, upper = read_pair(code, pc)
    return None if upper & I_BIT else lower >> 25


def jump_table_targets(code: bytes, pc: int) -> list[int]:
    """Collects contiguous `B <target>` entries immediately after a JR + delay slot."""
    targets: list[int] = []
    cur = (pc + 16) & (len(code) - 1)
    seen_cur: set[int] = set()
    while cur not in seen_cur and lower_opcode(code, cur) == 0x20:
        seen_cur.add(cur)
        off = read_pair(code, cur)[0] & 0x7FF
        off -= 0x800 if off & 0x400 else 0
        targets.append((cur + 8 + off * 8) & (len(code) - 1))
        nxt = (cur + 8) & (len(code) - 1)
        cur = (cur + 16) & (len(code) - 1) if read_pair(code, nxt)[0] == NOP_LOWER else nxt
    return targets


def successors(code: bytes, pc: int, returns: set[int]) -> tuple[list[int], int | None]:
    """Targets of the branch at `pc` and the BAL return address it links."""
    op = lower_opcode(code, pc)
    if op in JUMP_REGISTER:
        return sorted(returns | set(jump_table_targets(code, pc))), None
    if op not in DIRECT and op not in CONDITIONAL:
        return [], None
    offset = read_pair(code, pc)[0] & 0x7FF
    offset -= 0x800 if offset & 0x400 else 0
    link = (pc + 16) & (len(code) - 8) if op == JUMP_LINK else None
    return [(pc + 8 + offset * 8) & (len(code) - 1)], link


def ends_after_delay_slot(code: bytes, pc: int) -> bool:
    """True for an E bit or an unconditional jump: no fall through past pc + 8."""
    if read_pair(code, pc)[1] & E_BIT:
        return True
    return lower_opcode(code, pc) in (*DIRECT, *JUMP_REGISTER)


def walk(code: bytes, entries: list[int], returns: set[int]) -> tuple[set[int], set[int]]:
    """Returns the pairs reached and the BAL return addresses found on the way."""
    seen: set[tuple[int, bool]] = set()
    links: set[int] = set()
    work = [(pc, False) for pc in entries]
    while work:
        pc, final = work.pop()
        if (pc, final) in seen:
            continue
        seen.add((pc, final))
        targets, link = successors(code, pc, returns)
        work.extend((target, False) for target in targets)
        if link is not None:
            links.add(link)
        if not final:
            work.append(((pc + 8) & (len(code) - 1), ends_after_delay_slot(code, pc)))
    return {pc for pc, _ in seen}, links


def reachable_pairs(code: bytes, entries: list[int]) -> list[int]:
    """Over-approximates control flow including JR jump tables."""
    returns: set[int] = set()
    reached, links = walk(code, entries, returns)
    while not links <= returns:
        returns |= links
        reached, links = walk(code, entries, returns)
    return sorted(reached)
