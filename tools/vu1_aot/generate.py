"""Emits small basic-block C++ functions + O(1) dispatch table for VU1."""

import argparse
import json
from pathlib import Path

from emit_cpp import (
    D_BIT,
    E_BIT,
    I_BIT,
    M_BIT,
    T_BIT,
    try_emit_branch_eval,
    try_emit_lower_nonbranch,
    try_emit_upper,
)
from emit_fmac_lanes import try_emit_fmac_lanes
from flag_liveness import unread_fmac_pcs
from program_end import END_CHECK, emit_program_end, program_end_pair
from program_flow import (
    BRANCH_OPS,
    CODE_SIZE,
    JUMP_LINK,
    JUMP_REGISTER,
    NOP_LOWER,  # noqa: F401  test_generate.py lê generate.NOP_LOWER
    lower_opcode,
    reachable_pairs,
    read_pair,
    successors,
)

# PATH1 copies one qword at cycle boundaries, after that cycle's store commits.
END_PAIR_CYCLE = "if (s->m_xgkick.active) s->advanceOneCycle(); else ++s->m_cycle; ++ran;"
# commitReadyPipelines also merges the DIV status bits when Q becomes ready.
COMMIT_DUE = ("if ((s->m_flagMask | s->m_storeMask) != 0u || "
              "(s->m_fdiv.valid && s->m_cycle >= s->m_fdiv.readyCycle)) s->commitReadyPipelines();")


def code_hash(code: bytes) -> int:
    """Same FNV-1a as ps2_vu1_code_hash.h."""
    value = 0xCBF29CE484222325
    for byte in code:
        value = ((value ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return value


def _pair_is_liftable_nonbranch(code: bytes, pc: int, mac: bool = False) -> bool:
    lower, upper = read_pair(code, pc)
    if upper & (E_BIT | M_BIT | D_BIT | T_BIT):
        return False
    if try_emit_upper(upper) is None:
        return False
    if upper & I_BIT:
        return True
    return try_emit_lower_nonbranch(lower, upper, mac) is not None


def _mark_unread(lines: list[str], pc: int, unread: set[int]) -> list[str]:
    if pc not in unread:
        return lines
    return ["s->m_flagsUnread = s->m_lazyFlags;", *lines, "s->m_flagsUnread = false;"]


def _emit_upper(upper: int, pc: int, unread: set[int],
                fmac_lanes: bool) -> tuple[list[str], list[str], bool, bool]:
    """(pre, post, reads_q, writes_vf0) with the unread mark already applied."""
    lanes = try_emit_fmac_lanes(upper, pc in unread) if fmac_lanes else None
    if lanes is not None:
        return lanes
    scalar = try_emit_upper(upper)
    if scalar is None:
        raise ValueError(f"upper 0x{upper:08X} em 0x{pc:04X} sem traducao; "
                         "esperado um par aceito por _pair_is_liftable_nonbranch")
    u_pre, u_post, reads_q, writes_vf0 = scalar
    return u_pre, _mark_unread(u_post, pc, unread), reads_q, writes_vf0


def _emit_nonbranch_step(code: bytes, pc: int, exit_pc: int,
                         unread: set[int] = frozenset(), fmac_lanes: bool = False,
                         mac: bool = False) -> list[str]:
    lower, upper = read_pair(code, pc)
    u_pre, u_post, reads_q, writes_vf0 = _emit_upper(upper, pc, unread, fmac_lanes)
    if upper & I_BIT:
        l_lines = [f"{{ float imm = 0.0f; const uint32_t w = 0x{lower:08X}u; std::memcpy(&imm, &w, 4); s->m_state.i = s->normalizeOperand(imm); }}"]
        writes_fdiv = False
    else:
        l_lines, writes_fdiv = try_emit_lower_nonbranch(lower, upper, mac)

    lines = [
        COMMIT_DUE,
    ]
    if reads_q or writes_fdiv:
        lines.append(f"if (s->m_fdiv.valid && s->m_cycle < s->m_fdiv.readyCycle) {{ s->m_state.pc = 0x{exit_pc:04X}u; s->m_state.cycles = s->m_cycle; return ran; }}")
    lines.extend(u_pre)
    lines.extend(l_lines)
    lines.extend(u_post)
    if writes_vf0:
        lines.append("s->m_state.vf[0][0] = 0.0f; s->m_state.vf[0][1] = 0.0f; s->m_state.vf[0][2] = 0.0f; s->m_state.vf[0][3] = 1.0f;")
    lines.append(END_PAIR_CYCLE)
    return lines


def _emit_branch_and_delay(code: bytes, br_pc: int, ds_pc: int, start_pc: int, stale: int = 0,
                           unread: set[int] = frozenset(), fmac_lanes: bool = False,
                           mac: bool = False) -> list[str]:
    br_lo, br_hi = read_pair(code, br_pc)
    u_pre, u_post, reads_q, writes_vf0 = _emit_upper(br_hi, br_pc, unread, fmac_lanes)
    cond, target_expr, br_extra = try_emit_branch_eval(br_lo, br_pc, len(code), stale)
    next_pc = (ds_pc + 8) & (len(code) - 1)

    lines = [
        COMMIT_DUE,
    ]
    if reads_q:
        # Leaving here hands the branch to the interpreter, which needs the old VI.
        keep = f"s->recordViWriteForBranch({stale}u, viBackup); " if stale else ""
        lines.append(f"if (s->m_fdiv.valid && s->m_cycle < s->m_fdiv.readyCycle) {{ {keep}s->m_state.pc = 0x{br_pc:04X}u; s->m_state.cycles = s->m_cycle; return ran; }}")
    lines.append(f"const bool brTaken = ({cond});")
    lines.append(f"const uint32_t brTarget = {target_expr};")
    lines.extend(u_pre)
    lines.extend(br_extra)
    lines.extend(u_post)
    if writes_vf0:
        lines.append("s->m_state.vf[0][0] = 0.0f; s->m_state.vf[0][1] = 0.0f; s->m_state.vf[0][2] = 0.0f; s->m_state.vf[0][3] = 1.0f;")
    lines.append(END_PAIR_CYCLE)
    lines.append("{")
    lines.extend("    " + ln for ln in _emit_nonbranch_step(code, ds_pc, ds_pc, unread, fmac_lanes, mac))
    lines.append("}")
    lines.append(f"const uint32_t exitPc = brTaken ? (brTarget & s->microAddressMask()) : 0x{next_pc:04X}u;")
    lines.append(f"if (exitPc == 0x{start_pc:04X}u) {{ s->m_state.pc = 0x{start_pc:04X}u; goto L_start; }}")
    lines.append("s->m_state.pc = exitPc; s->m_state.cycles = s->m_cycle; return ran;")
    return lines


def _find_leaders(code: bytes, pcs: list[int], entries: list[int]) -> set[int]:
    pc_set = set(pcs)
    leaders: set[int] = set(entries)
    returns: set[int] = set()
    for pc in pcs:
        op = lower_opcode(code, pc)
        if op == JUMP_LINK:
            returns.add((pc + 16) & (len(code) - 8))
    for pc in pcs:
        targets, _ = successors(code, pc, returns)
        for t in targets:
            if t in pc_set:
                leaders.add(t)
        op = lower_opcode(code, pc)
        if op in BRANCH_OPS:
            after = (pc + 16) & (len(code) - 1)
            if after in pc_set:
                leaders.add(after)
    return leaders


def delayed_vi_write(lower: int) -> int | None:
    """VI register whose old value the very next branch still reads."""
    op = lower >> 25
    vt = (lower >> 16) & 0x1F
    vs = (lower >> 11) & 0x1F
    reg = 0
    if op in (0x08, 0x09):
        reg = vt
    elif op == 0x40:
        f1 = lower & 0x3F
        f2 = (lower & 0x3) | ((lower >> 4) & 0x7C)
        if f1 in (0x30, 0x31, 0x34, 0x35):
            reg = (lower >> 6) & 0x1F
        elif f1 == 0x32 or (f1 >= 0x3C and f2 in (0x35, 0x37, 0x3C)):
            reg = vt
        elif f1 >= 0x3C and f2 in (0x34, 0x36):
            reg = vs
    return reg or None


def branch_reads(code: bytes, pc: int) -> set[int]:
    op = lower_opcode(code, pc)
    lower = read_pair(code, pc)[0]
    vs, vt = (lower >> 11) & 0x1F, (lower >> 16) & 0x1F
    if op in (0x28, 0x29):
        return {vs, vt}
    return {vs} if op in (*JUMP_REGISTER, 0x2C, 0x2D, 0x2E, 0x2F) else set()


def _stale_vi(code: bytes, pc: int) -> int | None:
    lower, upper = read_pair(code, pc)
    return None if upper & I_BIT else delayed_vi_write(lower)


def _delay_slot_feeds_a_branch(code: bytes, br_pc: int) -> bool:
    ds = (br_pc + 8) & (len(code) - 1)
    reg = _stale_vi(code, ds)
    if reg is None:
        return False
    if lower_opcode(code, br_pc) in JUMP_REGISTER:
        return True
    targets = [*successors(code, br_pc, set())[0], (ds + 8) & (len(code) - 1)]
    return any(reg in branch_reads(code, target) for target in targets)


def _branch_pair_liftable(code: bytes, br_pc: int, mac: bool = False) -> bool:
    lower, upper = read_pair(code, br_pc)
    if upper & (E_BIT | M_BIT | D_BIT | T_BIT) or try_emit_upper(upper) is None:
        return False
    return (lower_opcode(code, br_pc) in BRANCH_OPS
            and try_emit_branch_eval(lower, br_pc, len(code)) is not None
            and _pair_is_liftable_nonbranch(code, (br_pc + 8) & (len(code) - 1), mac)
            and not _delay_slot_feeds_a_branch(code, br_pc))


def _emit_interpreted_step(pc: int, code_size: int, pending_p_blocks: bool = False) -> list[str]:
    """One pair through the interpreter itself; leaves unless the block may go on."""
    next_pc = (pc + 8) & (code_size - 1)
    # Lifted pairs never commit P, so the pair that may read it does it first.
    p_due = " || s->m_efu[0].valid || s->m_efu[1].valid" if pending_p_blocks else ""
    ready = "compiledStateReadyBesidesP" if pending_p_blocks else "compiledStateReady"
    return [
        f"if ((s->m_flagMask | s->m_storeMask) != 0u || s->m_fdiv.valid{p_due}) s->commitReadyPipelines();",
        f"s->m_state.pc = 0x{pc:04X}u;",
        f"const auto outcome = s->stepPair(s->getDecodedInstructionPairForPc(context.vuCode, context.codeSize, context.memory, 0x{pc:04X}u), context);",
        "++ran;",
        f"if (outcome != VU1Interpreter::StepOutcome::Running || s->m_state.pc != 0x{next_pc:04X}u || !s->{ready}()",
        "    || s->m_cycle + 68u >= context.budgetEnd) { s->m_state.cycles = s->m_cycle; return ran; }",
    ]


def _may_interpret(code: bytes, pc: int) -> bool:
    lower, upper = read_pair(code, pc)
    if upper & (E_BIT | M_BIT | D_BIT | T_BIT):
        return False
    return bool(upper & I_BIT) or (lower >> 25) not in BRANCH_OPS


def _build_block(code: bytes, start_pc: int, leaders: set[int], interpret_unliftable: bool = False,
                 mac: bool = False) -> tuple[list[int], tuple[int, int] | None]:
    """Returns (straight_pcs, optional (br_pc, ds_pc)) for a basic block."""
    straight: list[int] = []
    cur = start_pc
    while len(straight) < 64:
        lo, hi = read_pair(code, cur)
        if interpret_unliftable and _may_interpret(code, cur) and not _pair_is_liftable_nonbranch(code, cur, mac):
            straight.append(cur)
            cur = (cur + 8) & (len(code) - 1)
            if cur in leaders or cur == 0:
                break
            continue
        if hi & (E_BIT | M_BIT | D_BIT | T_BIT) or try_emit_upper(hi) is None:
            break
        op = None if (hi & I_BIT) else (lo >> 25)
        if op in BRANCH_OPS:
            if _branch_pair_liftable(code, cur, mac):
                return straight, (cur, (cur + 8) & (len(code) - 1))
            break
        if not _pair_is_liftable_nonbranch(code, cur, mac):
            break
        nxt = (cur + 8) & (len(code) - 1)
        # The write may only be compiled together with the branch that reads it.
        if _stale_vi(code, cur) in branch_reads(code, nxt) and (
                nxt in leaders or len(straight) >= 63 or not _branch_pair_liftable(code, nxt, mac)):
            break
        straight.append(cur)
        if nxt in leaders or nxt == 0:
            break
        cur = nxt
    return straight, None


def _backup_register(code: bytes, straight: list[int], br_pair: tuple[int, int] | None,
                     mac: bool = False) -> tuple[int, int]:
    """(register the branch reads stale, pc that saves it); (0, 0) when none."""
    if br_pair is None or not straight or not _pair_is_liftable_nonbranch(code, straight[-1], mac):
        return 0, 0
    reg = _stale_vi(code, straight[-1])
    if not reg or reg not in branch_reads(code, br_pair[0]):
        return 0, 0
    # Consecutive writes to it form one chain: the branch sees the value from
    # before the first one, as the interpreter does.
    first = len(straight) - 1
    while first > 0 and _pair_is_liftable_nonbranch(code, straight[first - 1], mac) \
            and _stale_vi(code, straight[first - 1]) == reg:
        first -= 1
    return reg, straight[first]


def block_functions(code: bytes, entries: list[int], interpret_unliftable: bool = False,
                    fmac_lanes: bool = False, pending_p_blocks: bool = False,
                    mac: bool = False, lift_end: bool = False) -> tuple[str, str, int, int]:
    """(lambdas, table assignments, block count, reachable pair count) of a blob."""
    pcs = reachable_pairs(code, entries)
    leaders = _find_leaders(code, pcs, entries)
    unread = unread_fmac_pcs(code, entries)
    blocks: list[tuple[int, str]] = []

    for start_pc in sorted(leaders):
        straight, br_pair = _build_block(code, start_pc, leaders, interpret_unliftable, mac)
        end = None
        if lift_end and br_pair is None:
            after = (straight[-1] + 8) & (len(code) - 1) if straight else start_pc
            end = program_end_pair(code, after, mac)
        if not straight and br_pair is None and end is None:
            continue
        pair_count = len(straight) + (2 if br_pair or end else 0)
        body: list[str] = ["uint64_t ran = 0u;"]
        if fmac_lanes:
            # Both switches are fixed for the whole run of a microprogram.
            body.append("const bool aotSkipFlags = s->m_lazyFlags && s->m_skipUnreadFlags; (void)aotSkipFlags;")
        body.append("L_start:")
        body.append(f"if (s->m_cycle + {pair_count + 4}u >= context.budgetEnd || s->m_stopRequested) {{ s->m_state.cycles = s->m_cycle; return ran; }}")
        stale, backup_pc = _backup_register(code, straight, br_pair, mac)
        for pc in straight:
            if stale and pc == backup_pc:
                body.append(f"const int32_t viBackup = s->m_state.vi[{stale}];")
            body.append("{")
            step = (_emit_nonbranch_step(code, pc, pc, unread, fmac_lanes, mac)
                    if _pair_is_liftable_nonbranch(code, pc, mac)
                    else _emit_interpreted_step(pc, len(code), pending_p_blocks))
            body.extend("    " + ln for ln in step)
            body.append("}")
        if br_pair is not None:
            br_pc, ds_pc = br_pair
            body.append("{")
            body.extend("    " + ln for ln in _emit_branch_and_delay(code, br_pc, ds_pc, start_pc, stale, unread,
                                                                    fmac_lanes, mac))
            body.append("}")
        elif end is not None:
            def step(pc: int) -> list[str]:
                return _emit_nonbranch_step(code, pc, pc, unread - set(end), fmac_lanes, mac)
            body.extend(emit_program_end(step, end, len(code)))
        else:
            exit_pc = (straight[-1] + 8) & (len(code) - 1)
            body.append(f"s->m_state.pc = 0x{exit_pc:04X}u; s->m_state.cycles = s->m_cycle; return ran;")
        fn = (
            f"    auto bb_{start_pc:04X} = [](VU1Interpreter *s, const RunContext &context) -> uint64_t {{\n"
            + "\n".join("        " + ln for ln in body)
            + "\n    };"
        )
        blocks.append((start_pc, fn))

    assigns = "\n".join(f"        table[0x{pc >> 3:03X}u] = +bb_{pc:04X};" for pc, _ in blocks)
    return "\n".join(fn for _, fn in blocks), assigns, len(blocks), len(pcs)


# The clipper of this SOCOM CA blob can be handed to the GPU (ps2_vu1_clip_pass.h).
# code_hash() of the blob the inventory names 0c72f450579ee02c.
CLIP_PASS_HASH = 0x982A4A9D7F7D06D6
CLIP_PASS_HOOK = ("        if (m_clipPassThrough && m_state.pc == vu1clip::kClipperEntryPc &&\n"
                  "            passClipperThrough(context)) { ++compiledCount; continue; }\n"
                  "        if (m_state.pc == vu1clip::kSegmentClipperEntryPc) m_clipPassLive = false;\n")


# Same blob: vertex commands as plain C++ (ps2_vu1_native.h).
NATIVE_VERTEX_HOOK = ("        if (m_pendingGpuBatch.active && m_state.pc == 0x1998u)\n"
                      "            m_pendingGpuBatch.active = false;\n"
                      "        if (m_pendingGpuBatch.active && !vu1native::isGpuBatchSafePc(m_state.pc))\n"
                      "            materializePendingGpuBatch(context);\n"
                      "        if (m_nativeVertices && vu1native::isNativeEntry(m_state.pc) &&\n"
                      "            runNativeCommand(context)) { ++compiledCount; continue; }\n")


def dispatch_body(functions: str, assigns: str, loop_prelude: str = "", pending_p_blocks: bool = False,
                  lift_end: bool = False) -> str:
    """Body shared by every compiled runner: guard, block table and loop."""
    # One P in flight is harmless to lifted pairs; two could commit out of order.
    p_in_flight = "(m_efu[0].valid && m_efu[1].valid)" if pending_p_blocks else "m_efu[0].valid || m_efu[1].valid"
    return (
        "    if (!m_fastTiming || m_vfMask != 0u || m_viMask != 0u || m_accMask != 0u ||\n"
        f"        {p_in_flight} || m_state.branchPending ||\n"
        "        m_state.ebit || m_state.haltAfterDelaySlot || m_viBranchBackupValid || context.inventoryOn)\n"
        "        return StepOutcome::NotCompiled;\n"
        "    using BlockFn = uint64_t (*)(VU1Interpreter *, const RunContext &);\n"
        + functions
        + "\n    static BlockFn table[2048]{};\n"
        "    static bool tableInit = [&]() {\n"
        + assigns
        + "\n        return true;\n    }();\n    (void)tableInit;\n"
        "    uint64_t compiledCount = 0u;\n"
        "    while (m_cycle + 4u < context.budgetEnd && !m_stopRequested)\n    {\n"
        + loop_prelude +
        "        const BlockFn fn = table[(m_state.pc >> 3) & 0x7FFu];\n"
        "        if (!fn) break;\n"
        "        const uint64_t ran = fn(this, context);\n"
        "        if (ran == 0u) break;\n"
        "        compiledCount += ran;\n"
        + (END_CHECK if lift_end else "") +
        "    }\n"
        "    if (compiledCount == 0u)\n        return StepOutcome::NotCompiled;\n"
        "    m_compiledPairs += (compiledCount - 1u);\n"
        "    return StepOutcome::Running;\n"
    )


COMMAND_TRACE_HOOK = "        if (vu1cmd::active()) vu1cmd::seePc(m_state.pc);\n"


def render(code: bytes, entries: list[int], interpret_unliftable: bool = False,
           fmac_lanes: bool = False, clip_pass_hook: bool = False, pending_p_blocks: bool = False,
           lift_mac_reads: bool = False, command_trace_hook: bool = False,
           native_vertex_hook: bool = False) -> str:
    for option, wanted in (("--clip-pass-hook", clip_pass_hook), ("--native-vertex-hook", native_vertex_hook)):
        if wanted and code_hash(code) != CLIP_PASS_HASH:
            raise ValueError(f"{option} com blob 0x{code_hash(code):016x}; "
                             f"esperado 0x{CLIP_PASS_HASH:016x} (SOCOM CA 0c72f450579ee02c)")
    functions, assigns, blocks, pairs = block_functions(code, entries, interpret_unliftable, fmac_lanes,
                                                        pending_p_blocks, lift_mac_reads)
    return (
        f"// Generated by tools/vu1_aot/generate.py ({blocks} basic blocks, {pairs} reachable pairs). Do not edit.\n"
        "uint64_t VU1Interpreter::compiledCodeHash()\n{\n"
        f"    return 0x{code_hash(code):016X}ull;\n}}\n\n"
        "VU1Interpreter::StepOutcome VU1Interpreter::runCompiledPair(const RunContext &context)\n{\n"
        + dispatch_body(functions, assigns, (COMMAND_TRACE_HOOK if command_trace_hook else "")
                        + (CLIP_PASS_HOOK if clip_pass_hook else "")
                        + (NATIVE_VERTEX_HOOK if native_vertex_hook else ""), pending_p_blocks)
        + "}\n"
    )


def write_if_changed(path: Path, text: str) -> bool:
    """Writes `text` unless the file already holds it; True when it wrote."""
    if path.is_file() and path.read_text() == text:
        return False
    path.write_text(text)
    return True


def entries_from_inventory(inventory: Path, blob_hash: str) -> list[int]:
    programs = json.loads(inventory.read_text())
    entries = sorted({p["startPC"] for p in programs if p["hash"] == blob_hash})
    if not entries:
        raise ValueError(f"inventario sem entradas para o hash '{blob_hash}': {inventory}")
    return entries


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("blob", type=Path, help="<hash>.bin written by PS2X_VU1_DUMP_PROGS")
    parser.add_argument("inventory", type=Path, help="inventory.json from the same run")
    parser.add_argument("output", type=Path)
    parser.add_argument("--interpret-unliftable", action="store_true",
                        help="keep a block going through stepPair on pairs it cannot lift")
    parser.add_argument("--fmac-lanes", action="store_true",
                        help="emit ADD/SUB/MUL/MADD/MSUB as four-lane SSE with the flag exits inline")
    parser.add_argument("--clip-pass-hook", action="store_true",
                        help="let PS2X_VU1_GPU_CLIP skip the clipper of blob 0c72f450579ee02c")
    parser.add_argument("--pending-p-blocks", action="store_true",
                        help="keep running compiled blocks while one EFU result (P) is in flight")
    parser.add_argument("--lift-mac-reads", action="store_true",
                        help="compile FMEQ/FMAND/FMOR instead of stepping them")
    parser.add_argument("--command-trace-hook", action="store_true",
                        help="feed PS2X_VU1_TRACE_COMMANDS; for measuring, not for playing")
    parser.add_argument("--native-vertex-hook", action="store_true",
                        help="let PS2X_VU1_NATIVE run vertex commands of that blob as plain C++")
    args = parser.parse_args()
    code = args.blob.read_bytes()
    if len(code) != CODE_SIZE:
        raise ValueError(f"blob com {len(code)} bytes, esperado {CODE_SIZE}: {args.blob}")
    entries = entries_from_inventory(args.inventory, args.blob.stem)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    # An unchanged .inc keeps its mtime, so the AOT unity is not recompiled.
    write_if_changed(args.output, render(code, entries, args.interpret_unliftable, args.fmac_lanes,
                                         args.clip_pass_hook, args.pending_p_blocks,
                                         args.lift_mac_reads, args.command_trace_hook,
                                         args.native_vertex_hook))
    pcs = reachable_pairs(code, entries)
    print(f"{len(pcs)} pares alcancaveis, entradas {entries} -> {args.output}")


if __name__ == "__main__":
    main()
