"""Four-lane SSE emitter for the VU1 FMAC instructions (`generate.py --fmac-lanes`)."""

from dataclasses import dataclass

# Every operand form of ADD, SUB, MADD, MSUB and MUL, keyed by the opcode of
# the plain encoding or by the special index of the ACC encoding.
_BROADCAST_KINDS = ("add", "sub", "muladd", "mulsub")
_OTHER_FORMS: dict[int, tuple[str, str]] = {
    0x1C: ("mul", "q"), 0x1E: ("mul", "i"),
    0x20: ("add", "q"), 0x21: ("muladd", "q"), 0x22: ("add", "i"), 0x23: ("muladd", "i"),
    0x24: ("sub", "q"), 0x25: ("mulsub", "q"), 0x26: ("sub", "i"), 0x27: ("mulsub", "i"),
    0x28: ("add", "vector"), 0x29: ("muladd", "vector"), 0x2A: ("mul", "vector"),
    0x2C: ("sub", "vector"), 0x2D: ("mulsub", "vector"),
}
_SINGLE_OPERATION = ("add", "sub", "mul")


@dataclass(frozen=True)
class FmacForm:
    kind: str
    source: str
    broadcast_lane: int
    to_acc: bool


def decode_fmac_form(upper: int) -> FmacForm | None:
    """Form of a vectorizable FMAC, or None (MAX, ITOF, outer products, NOP...)."""
    op = upper & 0x3F
    to_acc = op >= 0x3C
    index = ((upper & 0x3) | ((upper >> 4) & 0x7C)) if to_acc else op
    if index <= 0x0F:
        return FmacForm(_BROADCAST_KINDS[index >> 2], "broadcast", index & 3, to_acc)
    if 0x18 <= index <= 0x1B:
        return FmacForm("mul", "broadcast", index & 3, to_acc)
    if index not in _OTHER_FORMS:
        return None
    kind, source = _OTHER_FORMS[index]
    return FmacForm(kind, source, 0, to_acc)


def component_lanes(dest: int) -> int:
    """DEST has x in bit 3; SSE lane masks have x in bit 0."""
    return sum(1 << c for c in range(4) if dest & (8 >> c))


def _operand_lines(form: FmacForm, ft: int, fs: int) -> list[str]:
    source = {
        "broadcast": f"vu1lanes::splatNormalized(s->m_state.vf[{ft}][{form.broadcast_lane}])",
        "q": "vu1lanes::splatNormalized(s->m_state.q)",
        "i": "vu1lanes::splatNormalized(s->m_state.i)",
        "vector": f"vu1lanes::loadNormalized(s->m_state.vf[{ft}])",
    }[form.source]
    lines = [f"const __m128 uS = vu1lanes::loadNormalized(s->m_state.vf[{fs}]);",
             f"const __m128 uT = {source};"]
    if form.kind in _SINGLE_OPERATION:
        intrinsic = {"add": "_mm_add_ps", "sub": "_mm_sub_ps", "mul": "_mm_mul_ps"}[form.kind]
        lines.append(f"const __m128 uVec = {intrinsic}(uS, uT);")
        return lines
    # Product and sum stay two rounded operations, as on the PS2: no fused FMA.
    intrinsic = "_mm_add_ps" if form.kind == "muladd" else "_mm_sub_ps"
    lines.append("const __m128 uAccRaw = _mm_loadu_ps(s->m_state.acc);")
    lines.append(f"const __m128 uVec = {intrinsic}(vu1lanes::normalizeOperands(uAccRaw), _mm_mul_ps(uS, uT));")
    return lines


def _scalar_call(upper: int, dest: int, target: str, to_acc: bool, unread: bool) -> list[str]:
    call = f"s->applyFmacDestAcc(uRes, {dest}u);" if to_acc else f"s->applyFmacDest({target}, uRes, {dest}u);"
    lines = [f"s->m_currentUpperInstruction = 0x{upper:08X}u;",
             "float uRes[4]; _mm_storeu_ps(uRes, uVec);",
             call]
    if unread:
        return ["s->m_flagsUnread = s->m_lazyFlags;", *lines, "s->m_flagsUnread = false;"]
    return lines


def _guarded(condition: str, fast: list[str], slow: list[str]) -> list[str]:
    return [f"if ({condition}) {{", *("    " + ln for ln in fast), "} else {",
            *("    " + ln for ln in slow), "}"]


def _unread_post(form: FmacForm, lanes: int, target: str, writes: bool, slow: list[str]) -> list[str]:
    """Inline copy of the early exits of resolveFmacFlags under SKIP_UNREAD_FLAGS."""
    if form.kind in _SINGLE_OPERATION:
        condition = f"aotSkipFlags && (vu1lanes::singleOpLimitLanes(uVec) & 0x{lanes:X}u) == 0u"
        value = "vu1lanes::normalizeOperands(uVec)"
    else:
        condition = f"aotSkipFlags && (vu1lanes::sumKeepsRangeLanes(uVec, uAccRaw) & 0x{lanes:X}u) == 0x{lanes:X}u"
        value = "uVec"
    fast = [f"vu1lanes::storeLanes({target}, {value}, 0x{lanes:X}u);"] if writes else []
    return _guarded(condition, fast, slow)


def _read_post(form: FmacForm, lanes: int, target: str, writes: bool, slow: list[str]) -> list[str]:
    """Inline copy of the all-normal exit of classifyFmacSimd; sums need doubles."""
    if form.kind not in _SINGLE_OPERATION:
        return slow
    fast = ["s->queueFmacFlags(vu1lanes::macSignBits(uNegative), uNegative != 0u ? 0x2u : 0u, 0u);"]
    if writes:
        fast.append(f"vu1lanes::storeLanes({target}, uVec, 0x{lanes:X}u);")
    condition = f"s->m_simdFlags && vu1lanes::singleResultIsNormal(uVec, 0x{lanes:X}u, uNegative)"
    return ["uint32_t uNegative = 0u;", *_guarded(condition, fast, slow)]


def try_emit_fmac_lanes(upper: int, unread: bool) -> tuple[list[str], list[str], bool, bool] | None:
    """(pre, post, reads_q, writes_vf0) like emit_cpp.try_emit_upper, or None.

    `unread` is the flag_liveness verdict for this pair; the caller must not
    wrap the result in m_flagsUnread again.
    """
    form = decode_fmac_form(upper)
    dest = (upper >> 21) & 0xF
    if form is None or dest == 0:
        return None
    ft = (upper >> 16) & 0x1F
    fs = (upper >> 11) & 0x1F
    fd = (upper >> 6) & 0x1F
    target = "s->m_state.acc" if form.to_acc else f"s->m_state.vf[{fd}]"
    writes = form.to_acc or fd != 0
    lanes = component_lanes(dest)
    slow = _scalar_call(upper, dest, target, form.to_acc, unread)
    post = (_unread_post if unread else _read_post)(form, lanes, target, writes, slow)
    return _operand_lines(form, ft, fs), post, form.source == "q", (not form.to_acc and fd == 0)
