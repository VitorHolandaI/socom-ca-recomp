"""C++ instruction emitter for VU1 basic-block AOT (uses `s->` interpreter pointer)."""

E_BIT = 0x40000000
I_BIT = 0x80000000
M_BIT = 0x20000000
D_BIT = 0x10000000
T_BIT = 0x08000000


def _sign11(v: int) -> int:
    v &= 0x7FF
    return v - 0x800 if (v & 0x400) else v


def _sign5(v: int) -> int:
    v &= 0x1F
    return v - 0x20 if (v & 0x10) else v


def _dest_mask(instr: int) -> int:
    return (instr >> 21) & 0xF


def _emit_dest_assign(dst_expr: str, src_expr: str, dest: int) -> list[str]:
    return [f"{dst_expr}[{c}] = {src_expr}[{c}];" for c in range(4) if dest & (8 >> c)]


def _emit_itof(fs: int, c: int, scale: str) -> str:
    div = f" / {scale}" if scale else ""
    return f"{{ int32_t iv; std::memcpy(&iv, &s->m_state.vf[{fs}][{c}], 4); uRes[{c}] = static_cast<float>(iv){div}; }}"


def _emit_ftoi(fs: int, c: int, scale: str) -> str:
    mul = f" * {scale}" if scale else ""
    value = f"static_cast<double>(s->normalizeOperand(s->m_state.vf[{fs}][{c}])){mul}"
    return f"{{ int32_t iv = static_cast<int32_t>(std::clamp({value}, -2147483648.0, 2147483647.0)); std::memcpy(&uRes[{c}], &iv, 4); }}"


def _try_emit_upper_special(upper: int, dest: int, ft: int, fs: int) -> tuple[list[str], list[str], bool, bool] | None:
    sop = (upper & 0x3) | ((upper >> 4) & 0x7C)
    if sop in (0x2F, 0x30):  # NOP
        return [], [], False, False
    if sop <= 0x0F or (0x18 <= sop <= 0x1B):  # ADDAbc/SUBAbc/MADDAbc/MSUBAbc/MULAbc
        bc = sop & 3
        pre = ["float uRes[4];", f"const float uBc = s->normalizeOperand(s->m_state.vf[{ft}][{bc}]);"]
        for c in range(4):
            if not (dest & (8 >> c)):
                continue
            s_expr = f"s->normalizeOperand(s->m_state.vf[{fs}][{c}])"
            a_expr = f"s->normalizeOperand(s->m_state.acc[{c}])"
            if sop < 4:
                expr = f"{s_expr} + uBc"
            elif sop < 8:
                expr = f"{s_expr} - uBc"
            elif sop < 12:
                expr = f"{a_expr} + {s_expr} * uBc"
            elif sop < 16:
                expr = f"{a_expr} - {s_expr} * uBc"
            else:
                expr = f"{s_expr} * uBc"
            pre.append(f"uRes[{c}] = {expr};")
        post = [f"s->m_currentUpperInstruction = 0x{upper:08X}u;", f"s->applyFmacDestAcc(uRes, {dest}u);"]
        return pre, post, False, False
    if sop == 0x1D:  # ABS (writes vf[ft])
        pre = ["float uRes[4];"]
        for c in range(4):
            if dest & (8 >> c):
                pre.append(f"uRes[{c}] = std::fabs(s->normalizeOperand(s->m_state.vf[{fs}][{c}]));")
        post = [] if ft == 0 else _emit_dest_assign(f"s->m_state.vf[{ft}]", "uRes", dest)
        return pre, post, False, False
    if sop in (0x1C, 0x1E, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
               0x28, 0x29, 0x2A, 0x2C, 0x2D, 0x2E):
        reads_q = sop in (0x1C, 0x20, 0x21, 0x24, 0x25)
        reads_i = sop in (0x1E, 0x22, 0x23, 0x26, 0x27)
        pre = ["float uRes[4];"]
        if reads_q:
            pre.append("const float uQ = s->normalizeOperand(s->m_state.q);")
        if reads_i:
            pre.append("const float uI = s->normalizeOperand(s->m_state.i);")
        for c in range(4):
            if not (dest & (8 >> c)):
                continue
            s_expr = f"s->normalizeOperand(s->m_state.vf[{fs}][{c}])"
            t_expr = f"s->normalizeOperand(s->m_state.vf[{ft}][{c}])"
            a_expr = f"s->normalizeOperand(s->m_state.acc[{c}])"
            if sop == 0x1C: expr = f"{s_expr} * uQ"
            elif sop == 0x1E: expr = f"{s_expr} * uI"
            elif sop == 0x20: expr = f"{s_expr} + uQ"
            elif sop == 0x21: expr = f"{a_expr} + {s_expr} * uQ"
            elif sop == 0x22: expr = f"{s_expr} + uI"
            elif sop == 0x23: expr = f"{a_expr} + {s_expr} * uI"
            elif sop == 0x24: expr = f"{s_expr} - uQ"
            elif sop == 0x25: expr = f"{a_expr} - {s_expr} * uQ"
            elif sop == 0x26: expr = f"{s_expr} - uI"
            elif sop == 0x27: expr = f"{a_expr} - {s_expr} * uI"
            elif sop == 0x28: expr = f"{s_expr} + {t_expr}"
            elif sop == 0x29: expr = f"{a_expr} + {s_expr} * {t_expr}"
            elif sop == 0x2A: expr = f"{s_expr} * {t_expr}"
            elif sop == 0x2C: expr = f"{s_expr} - {t_expr}"
            elif sop == 0x2D: expr = f"{a_expr} - {s_expr} * {t_expr}"
            else:  # OPMULA
                expr = "0.0f" if c == 3 else f"s->normalizeOperand(s->m_state.vf[{fs}][{(c + 1) % 3}]) * s->normalizeOperand(s->m_state.vf[{ft}][{(c + 2) % 3}])"
            pre.append(f"uRes[{c}] = {expr};")
        post = [f"s->m_currentUpperInstruction = 0x{upper:08X}u;", f"s->applyFmacDestAcc(uRes, {dest}u);"]
        return pre, post, reads_q, False
    if 0x10 <= sop <= 0x17:  # ITOF0..FTOI15 (write vf[ft])
        scale = ("", "16.0f", "4096.0f", "32768.0f")[sop & 3]
        pre = ["float uRes[4];"]
        for c in range(4):
            if dest & (8 >> c):
                pre.append(_emit_itof(fs, c, scale) if sop < 0x14 else _emit_ftoi(fs, c, scale))
        post = [] if ft == 0 else _emit_dest_assign(f"s->m_state.vf[{ft}]", "uRes", dest)
        return pre, post, False, False
    return None


def try_emit_upper(upper: int) -> tuple[list[str], list[str], bool, bool] | None:
    """Returns (pre_lines, post_lines, reads_q, writes_vf0) or None for fallback."""
    op = upper & 0x3F
    dest = _dest_mask(upper)
    ft = (upper >> 16) & 0x1F
    fs = (upper >> 11) & 0x1F
    fd = (upper >> 6) & 0x1F

    if op >= 0x3C:
        return _try_emit_upper_special(upper, dest, ft, fs)
    if op > 0x2F:
        return None

    reads_q = op in (0x1C, 0x20, 0x21, 0x24, 0x25)
    reads_i = op in (0x1D, 0x1E, 0x1F, 0x22, 0x23, 0x26, 0x27)
    is_fmac = op not in (0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x1D, 0x1F, 0x2B, 0x2F)

    pre = ["float uRes[4];"]
    if op <= 0x1B:
        pre.append(f"const float uBc = s->normalizeOperand(s->m_state.vf[{ft}][{op & 3}]);")
    if reads_q:
        pre.append("const float uQ = s->normalizeOperand(s->m_state.q);")
    if reads_i:
        pre.append("const float uI = s->normalizeOperand(s->m_state.i);")

    for c in range(4):
        if not (dest & (8 >> c)):
            continue
        s_expr = f"s->normalizeOperand(s->m_state.vf[{fs}][{c}])"
        t_expr = f"s->normalizeOperand(s->m_state.vf[{ft}][{c}])"
        a_expr = f"s->normalizeOperand(s->m_state.acc[{c}])"
        if op <= 0x03: expr = f"{s_expr} + uBc"
        elif op <= 0x07: expr = f"{s_expr} - uBc"
        elif op <= 0x0B: expr = f"{a_expr} + {s_expr} * uBc"
        elif op <= 0x0F: expr = f"{a_expr} - {s_expr} * uBc"
        elif op <= 0x13: expr = f"({s_expr} > uBc) ? {s_expr} : uBc"
        elif op <= 0x17: expr = f"({s_expr} < uBc) ? {s_expr} : uBc"
        elif op <= 0x1B: expr = f"{s_expr} * uBc"
        elif op == 0x1C: expr = f"{s_expr} * uQ"
        elif op == 0x1D: expr = f"({s_expr} > uI) ? {s_expr} : uI"
        elif op == 0x1E: expr = f"{s_expr} * uI"
        elif op == 0x1F: expr = f"({s_expr} < uI) ? {s_expr} : uI"
        elif op == 0x20: expr = f"{s_expr} + uQ"
        elif op == 0x21: expr = f"{a_expr} + {s_expr} * uQ"
        elif op == 0x22: expr = f"{s_expr} + uI"
        elif op == 0x23: expr = f"{a_expr} + {s_expr} * uI"
        elif op == 0x24: expr = f"{s_expr} - uQ"
        elif op == 0x25: expr = f"{a_expr} - {s_expr} * uQ"
        elif op == 0x26: expr = f"{s_expr} - uI"
        elif op == 0x27: expr = f"{a_expr} - {s_expr} * uI"
        elif op == 0x28: expr = f"{s_expr} + {t_expr}"
        elif op == 0x29: expr = f"{a_expr} + {s_expr} * {t_expr}"
        elif op == 0x2A: expr = f"{s_expr} * {t_expr}"
        elif op == 0x2B: expr = f"({s_expr} > {t_expr}) ? {s_expr} : {t_expr}"
        elif op == 0x2C: expr = f"{s_expr} - {t_expr}"
        elif op == 0x2D: expr = f"{a_expr} - {s_expr} * {t_expr}"
        elif op == 0x2E:
            expr = "0.0f" if c == 3 else f"{a_expr} - s->normalizeOperand(s->m_state.vf[{fs}][{(c + 1) % 3}]) * s->normalizeOperand(s->m_state.vf[{ft}][{(c + 2) % 3}])"
        else:
            expr = f"({s_expr} < {t_expr}) ? {s_expr} : {t_expr}"
        pre.append(f"uRes[{c}] = {expr};")

    post = []
    if is_fmac:
        post.append(f"s->m_currentUpperInstruction = 0x{upper:08X}u;")
        post.append(f"s->applyFmacDest(s->m_state.vf[{fd}], uRes, {dest}u);")
    elif fd != 0:
        post.extend(_emit_dest_assign(f"s->m_state.vf[{fd}]", "uRes", dest))
    return pre, post, reads_q, (fd == 0 and is_fmac)


def _emit_mac_read(op: int, vt: int, vs: int) -> list[str]:
    """FMEQ/FMAND/FMOR as execLower runs them: committed MAC against VI[is]."""
    if vt == 0:
        return []
    other = f"static_cast<uint32_t>(static_cast<uint16_t>(s->m_state.vi[{vs}]))"
    value = {0x18: f"(s->m_state.mac & 0xFFFFu) == {other}",
             0x1A: f"s->m_state.mac & {other}",
             0x1B: f"s->m_state.mac | {other}"}[op]
    return [f"s->m_state.vi[{vt}] = static_cast<int32_t>({value});"]


def try_emit_lower_nonbranch(lower: int, upper: int,
                             lift_mac_reads: bool = False) -> tuple[list[str], bool] | None:
    """Returns (lines, writes_fdiv) for non-branch lower op, or None for fallback."""
    if lower == 0 or lower == 0x8000033C:
        return [], False
    op = lower >> 25
    dest = _dest_mask(lower)
    vt = (lower >> 16) & 0x1F
    vs = (lower >> 11) & 0x1F
    vd = (lower >> 6) & 0x1F
    if lift_mac_reads and op in (0x18, 0x1A, 0x1B):
        return _emit_mac_read(op, vt, vs), False
    imm11 = _sign11(lower)
    imm5 = _sign5((lower >> 6) & 0x1F)

    if op == 0x00:  # LQ
        lines = [f"{{ const uint32_t addr = aotVuDataAddr(s->m_state.vi[{vs}], {imm11}, context.dataSize);"]
        if vt != 0:
            lines.append(f"  if (addr + 16u <= context.dataSize) {{ float tmp[4]; std::memcpy(tmp, context.vuData + addr, 16); s->applyDest(s->m_state.vf[{vt}], tmp, {dest}u); }}")
        lines.append("}")
        return lines, False
    if op == 0x01:  # SQ
        return [
            f"{{ const uint32_t addr = aotVuDataAddr(s->m_state.vi[{vt}], {imm11}, context.dataSize);",
            f"  if (addr + 16u <= context.dataSize) {{ uint32_t w[4]; std::memcpy(w, s->m_state.vf[{vs}], 16); s->queueStore(addr, w, {dest}u); }}",
            "}",
        ], False
    if op == 0x04:  # ILW
        if vt == 0:
            return [], False
        return [
            f"{{ const uint32_t addr = aotVuDataAddr(s->m_state.vi[{vs}], {imm11}, context.dataSize);",
            f"  if (addr + 16u <= context.dataSize) s->m_state.vi[{vt}] = aotReadIlwField(context.vuData, addr, {dest}u);",
            "}",
        ], False
    if op == 0x05:  # ISW
        return [
            f"{{ const uint32_t addr = aotVuDataAddr(s->m_state.vi[{vs}], {imm11}, context.dataSize);",
            f"  if (addr + 16u <= context.dataSize) {{ const uint32_t word = static_cast<uint32_t>(static_cast<uint16_t>(s->m_state.vi[{vt}])); const uint32_t w[4] = {{word, word, word, word}}; s->queueStore(addr, w, {dest}u); }}",
            "}",
        ], False
    if op in (0x08, 0x09):  # IADDIU / ISUBIU
        if vt == 0:
            return [], False
        imm15 = ((lower >> 10) & 0x7800) | (lower & 0x7FF)
        sign = "+" if op == 0x08 else "-"
        return [f"s->m_state.vi[{vt}] = static_cast<int16_t>(static_cast<uint16_t>(s->m_state.vi[{vs}]) {sign} {imm15}u);"], False

    if op == 0x40:
        f2 = (lower & 0x3) | ((lower >> 4) & 0x7C)
        f1 = lower & 0x3F
        if f1 == 0x30: return ([] if vd == 0 else [f"s->m_state.vi[{vd}] = static_cast<int16_t>(s->m_state.vi[{vs}] + s->m_state.vi[{vt}]);"]), False
        if f1 == 0x31: return ([] if vd == 0 else [f"s->m_state.vi[{vd}] = static_cast<int16_t>(s->m_state.vi[{vs}] - s->m_state.vi[{vt}]);"]), False
        if f1 == 0x32: return ([] if vt == 0 else [f"s->m_state.vi[{vt}] = static_cast<int16_t>(s->m_state.vi[{vs}] + {imm5});"]), False
        if f1 == 0x34: return ([] if vd == 0 else [f"s->m_state.vi[{vd}] = static_cast<int16_t>(static_cast<uint16_t>(s->m_state.vi[{vs}]) & static_cast<uint16_t>(s->m_state.vi[{vt}]));"]), False
        if f1 == 0x35: return ([] if vd == 0 else [f"s->m_state.vi[{vd}] = static_cast<int16_t>(static_cast<uint16_t>(s->m_state.vi[{vs}]) | static_cast<uint16_t>(s->m_state.vi[{vt}]));"]), False
        if f2 == 0x30: return ([] if vt == 0 else [f"{{ float tmp[4]; std::memcpy(tmp, s->m_state.vf[{vs}], 16); s->applyDest(s->m_state.vf[{vt}], tmp, {dest}u); }}"]), False
        if f2 == 0x31: return ([] if vt == 0 else [f"{{ float tmp[4] = {{s->m_state.vf[{vs}][1], s->m_state.vf[{vs}][2], s->m_state.vf[{vs}][3], s->m_state.vf[{vs}][0]}}; s->applyDest(s->m_state.vf[{vt}], tmp, {dest}u); }}"]), False
        if f2 == 0x34:  # LQI
            lines = [f"{{ const uint32_t addr = (static_cast<uint32_t>(static_cast<uint16_t>(s->m_state.vi[{vs}])) * 16u) & (context.dataSize - 1u);"]
            if vt != 0:
                lines.append(f"  if (addr + 16u <= context.dataSize) {{ float tmp[4]; std::memcpy(tmp, context.vuData + addr, 16); s->applyDest(s->m_state.vf[{vt}], tmp, {dest}u); }}")
            if vs != 0:
                lines.append(f"  s->m_state.vi[{vs}] = static_cast<int16_t>(s->m_state.vi[{vs}] + 1);")
            lines.append("}")
            return lines, False
        if f2 == 0x35:  # SQI
            lines = [
                f"{{ const uint32_t addr = (static_cast<uint32_t>(static_cast<uint16_t>(s->m_state.vi[{vt}])) * 16u) & (context.dataSize - 1u);",
                f"  if (addr + 16u <= context.dataSize) {{ uint32_t w[4]; std::memcpy(w, s->m_state.vf[{vs}], 16); s->queueStore(addr, w, {dest}u); }}",
            ]
            if vt != 0:
                lines.append(f"  s->m_state.vi[{vt}] = static_cast<int16_t>(s->m_state.vi[{vt}] + 1);")
            lines.append("}")
            return lines, False
        if f2 == 0x38:  # DIV
            return [f"s->execLower(0x{lower:08X}u, context.vuData, context.dataSize, context.gs, context.memory, 0x{upper:08X}u);"], True
        if f2 == 0x3C:  # MTIR; the fsf lane is in bits 22:21, not a dest mask
            if vt == 0:
                return [], False
            lane = (lower >> 21) & 3
            return [f"{{ uint32_t bits; std::memcpy(&bits, &s->m_state.vf[{vs}][{lane}], 4); s->m_state.vi[{vt}] = static_cast<int16_t>(bits & 0xFFFFu); }}"], False
        if f2 == 0x68: return ([] if vt == 0 else [f"s->m_state.vi[{vt}] = static_cast<int16_t>(s->m_state.top & 0xFFFFu);"]), False
        if f2 == 0x69: return ([] if vt == 0 else [f"s->m_state.vi[{vt}] = static_cast<int16_t>(s->m_state.itop & 0xFFFFu);"]), False
    return None


def try_emit_branch_eval(lower: int, pc: int, code_size: int, stale: int = 0) -> tuple[str, str, list[str]] | None:
    """Returns (taken_cond_expr, target_expr, extra_lines) for branch op, or None.

    `stale` is a VI register to read from `viBackup` instead of the live value.
    """
    op = lower >> 25
    vt = (lower >> 16) & 0x1F
    vs = (lower >> 11) & 0x1F
    imm11 = _sign11(lower)
    read_vs = "viBackup" if stale and vs == stale else f"s->m_state.vi[{vs}]"
    read_vt = "viBackup" if stale and vt == stale else f"s->m_state.vi[{vt}]"
    if op == 0x20:  # B
        target = (pc + 8 + imm11 * 8) & (code_size - 1)
        return "true", f"0x{target:04X}u", []
    if op == 0x21:  # BAL
        target = (pc + 8 + imm11 * 8) & (code_size - 1)
        link = ((pc + 16) // 8) & 0xFFFF
        extra = [f"s->m_state.vi[{vt}] = {link};"] if vt != 0 else []
        return "true", f"0x{target:04X}u", extra
    if op == 0x24:  # JR
        return "true", f"(static_cast<uint32_t>({read_vs}) & 0x7FFu) * 8u", []
    if op in (0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F):
        target = (pc + 8 + imm11 * 8) & (code_size - 1)
        cond = {
            0x28: f"static_cast<int16_t>({read_vs}) == static_cast<int16_t>({read_vt})",
            0x29: f"static_cast<int16_t>({read_vs}) != static_cast<int16_t>({read_vt})",
            0x2C: f"static_cast<int16_t>({read_vs}) < 0",
            0x2D: f"static_cast<int16_t>({read_vs}) > 0",
            0x2E: f"static_cast<int16_t>({read_vs}) <= 0",
            0x2F: f"static_cast<int16_t>({read_vs}) >= 0",
        }[op]
        return cond, f"0x{target:04X}u", []
    return None
