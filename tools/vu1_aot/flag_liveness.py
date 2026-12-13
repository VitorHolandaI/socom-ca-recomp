"""Finds the FMAC pairs whose MAC flags nothing can observe."""

from emit_cpp import E_BIT
from program_flow import (
    BRANCH_OPS,
    CODE_SIZE,
    CONDITIONAL,
    lower_opcode,
    read_pair,
    successors,
    walk,
)

MAC_READERS = (0x18, 0x1A, 0x1B)  # FMEQ, FMAND, FMOR
# FSEQ, FSSET, FSAND, FSOR read or rewrite sticky bits, which an unread FMAC
# merges early; any of them in a program turns the optimization off.
STATUS_USERS = (0x14, 0x15, 0x16, 0x17)
FMAC_LATENCY = 4

# A state is (pc, pending): pending is where control goes after a delay slot,
# None outside delay slots and () when the program ends there.
State = tuple[int, tuple[int, ...] | None]


def _is_fmac(code: bytes, pc: int) -> bool:
    upper = read_pair(code, pc)[1]
    op = upper & 0x3F
    if op >= 0x3C:
        op = (upper & 0x3) | ((upper >> 4) & 0x7C)
    # MAX/MINI, ABS, CLIP and NOP leave MAC alone.
    return op <= 0x2E and not 0x10 <= op <= 0x17 and op not in (0x1D, 0x1F, 0x2B)


def _return_addresses(code: bytes, entries: list[int]) -> set[int]:
    returns: set[int] = set()
    _, links = walk(code, entries, returns)
    while not links <= returns:
        returns |= links
        _, links = walk(code, entries, returns)
    return returns


def _next_states(code: bytes, state: State, returns: set[int]) -> list[State]:
    pc, pending = state
    if pending is not None:
        return [(target, None) for target in pending]
    after = (pc + 8) & (CODE_SIZE - 1)
    op = lower_opcode(code, pc)
    if op in BRANCH_OPS:
        targets, _ = successors(code, pc, returns)
        if op in CONDITIONAL:
            targets = [*targets, (pc + 16) & (CODE_SIZE - 1)]
        return [(after, tuple(targets))]
    return [(after, () if read_pair(code, pc)[1] & E_BIT else None)]


def _predecessors(code: bytes, entries: list[int]) -> dict[State, list[State]]:
    """Maps every reachable state to the states that can run right before it."""
    returns = _return_addresses(code, entries)
    before: dict[State, list[State]] = {(pc, None): [] for pc in entries}
    work: list[State] = list(before)
    seen: set[State] = set()
    while work:
        state = work.pop()
        if state in seen:
            continue
        seen.add(state)
        before.setdefault(state, [])
        for following in _next_states(code, state, returns):
            before.setdefault(following, []).append(state)
            work.append(following)
    return before


def _observable(code: bytes, before: dict[State, list[State]],
                start: list[State]) -> set[int]:
    """Walks back until an FMAC old enough to have shadowed all earlier ones."""
    seen_fmacs: set[int] = set()
    done: set[tuple[State, int]] = set()
    work = [(state, 1) for state in start]
    while work:
        state, distance = work.pop()
        if (state, distance) in done:
            continue
        done.add((state, distance))
        if _is_fmac(code, state[0]):
            seen_fmacs.add(state[0])
            if distance >= FMAC_LATENCY:
                continue
        deeper = min(distance + 1, FMAC_LATENCY)
        work.extend((previous, deeper) for previous in before[state])
    return seen_fmacs


def unread_fmac_pcs(code: bytes, entries: list[int]) -> set[int]:
    """FMAC pairs no MAC reader or program end can see, e.g. {0x0, 0x40}."""
    before = _predecessors(code, entries)
    if any(lower_opcode(code, pc) in STATUS_USERS for pc, _ in before):
        return set()
    observed: set[int] = set()
    for state in before:
        if lower_opcode(code, state[0]) in MAC_READERS:
            observed |= _observable(code, before, before[state])
        if state[1] == ():
            observed |= _observable(code, before, [state])
    return {pc for pc, _ in before if _is_fmac(code, pc)} - observed
