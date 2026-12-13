"""Compiles a microprogram's end: the E-bit pair and its delay slot."""

from collections.abc import Callable

from emit_cpp import D_BIT, E_BIT, I_BIT, M_BIT, T_BIT, try_emit_lower_nonbranch, try_emit_upper
from program_flow import read_pair

# Lines a block loop runs after a block, when program ends are compiled.
END_CHECK = ("        if (m_state.haltAfterDelaySlot) { m_compiledPairs += (compiledCount - 1u); "
             "return StepOutcome::Ended; }\n"
             "        if (m_state.ebit) break;\n")


def _liftable(code: bytes, pc: int, forbidden: int, mac: bool) -> bool:
    lower, upper = read_pair(code, pc)
    if upper & forbidden or try_emit_upper(upper & ~E_BIT) is None:
        return False
    return bool(upper & I_BIT) or try_emit_lower_nonbranch(lower, upper, mac) is not None


def program_end_pair(code: bytes, pc: int, mac: bool = False) -> tuple[int, int] | None:
    """(E pair pc, delay slot pc) when both translate; None keeps them interpreted."""
    if not read_pair(code, pc)[1] & E_BIT:
        return None
    delay = (pc + 8) & (len(code) - 1)
    if not _liftable(code, pc, M_BIT | D_BIT | T_BIT, mac):
        return None
    if not _liftable(code, delay, E_BIT | M_BIT | D_BIT | T_BIT, mac):
        return None
    return pc, delay


def emit_program_end(step: Callable[[int], list[str]], end: tuple[int, int], code_size: int) -> list[str]:
    """Both pairs, then the "ended" mark run() clears after flushing pipelines."""
    end_pc, delay_pc = end
    after = (delay_pc + 8) & (code_size - 1)
    # ebit is set between them: a delay slot that bails out resumes correctly.
    return ["{", *("    " + line for line in step(end_pc)), "}",
            "s->m_state.ebit = true;",
            "{", *("    " + line for line in step(delay_pc)), "}",
            f"s->m_state.haltAfterDelaySlot = true; s->m_state.pc = 0x{after:04X}u; "
            "s->m_state.cycles = s->m_cycle; return ran;"]
