"""Opt-in request observers, native leaves and fragments for a game's translation hook.

The emitter has already scheduled the SH-4 instructions. Extract the selected
charges from its reviewed C++ body instead of estimating them a second time.
Addresses, calling convention, supported paths and digests belong to the game.
"""
from dataclasses import dataclass
import hashlib
import re
import warnings


@dataclass(frozen=True)
class ShcCopy:
    """One reviewed SHC descending copy entry, issue timing v1."""
    entry: int
    digest: str
    table: int
    odd: bool
    handler: str = "dream::native::try_movstr"
    fp0 = False
    timing = "shc-copy"


@dataclass(frozen=True)
class TaskScan:
    """Verified syMng 1.04 normal entry, issue timing v1. The adapter includes native/system/scan.h."""
    entry: int
    digest: str
    table_base: int
    kind: str  # Task02, Task3, Task4
    handler: str = "dream::native::system::try_empty_scan"
    fp0: bool = False
    timing = "symng"


@dataclass(frozen=True)
class Request:
    """Observe normal entry once, before any native replacement or AOT fallback."""
    entry: int
    handler: str
    digest: str
    fp0: bool = False


@dataclass(frozen=True)
class Fragment:
    entry: int
    start: int
    tail: int
    handler: str
    digest: str
    timing: str = ""   # Empty keeps the two-argument API for custom adapters.
    fp0: bool = False


@dataclass(frozen=True)
class DrawCallees:
    """Each pair is (SH-4 entry, reviewed body digest), in DrawCalls order."""
    solid: tuple
    solid_alpha: tuple
    texture: tuple
    texture_alpha: tuple
    end: tuple
    color: tuple


@dataclass(frozen=True)
class ProjectionCallee:
    """Reviewed fp0 projection, result observer and parent resume fingerprint."""
    entry: int
    digest: str
    after: str
    resume_digest: str


@dataclass(frozen=True)
class Leaf:
    entry: int
    handler: str
    digest: str
    timing: str = "leaf"
    fp0: bool = False
    draw_callees: DrawCallees = None
    projection: "ProjectionCallee | None" = None


def _locate_symbol(source, symbol, fp0):
    if not re.fullmatch(r"[a-zA-Z_]\w*", symbol, re.ASCII):
        raise ValueError("invalid emitted symbol")
    variant = "__fp0(Ctx& c, Memory& m)" if fp0 else (
        "__resume(Ctx& c, Memory& m, std::uint32_t resume_pc)")
    signature = f"static void {symbol}{variant} {{"
    pos = source.index(signature)
    end = source.index("\n}", pos)
    return pos, source[pos:end].rstrip("\r")


def _locate(source, entry, fp0):
    return _locate_symbol(source, f"fn_{entry:08x}", fp0)


def _digest(body):
    return hashlib.sha256(body.replace("\r\n", "\n").encode()).hexdigest()


def fingerprint(source, entry, *, fp0=False):
    """Fingerprint exactly the selected body, including its poll and cycle charges."""
    return _digest(_locate(source, entry, fp0)[1])


def return_fingerprint(source, caller):
    """Review a return-chain caller by emitted symbol, including renamed functions."""
    return _digest(_locate_symbol(source, caller, False)[1])


@dataclass(frozen=True)
class ReturnCall:
    caller: str  # emitted symbol, before the __resume suffix
    digest: str
    pc: int
    callee: str


def bind_return_path(source, calls):
    """Guard all three reviewed direct calls, or fail the build before registering the path.

    The adapter includes dream/runtime/sh4/deferred_rte.h. The guest callees,
    including the restore routine, must have been verified for this revision.
    """
    if len(calls) != 3 or len({call.pc for call in calls}) != 3:
        raise ValueError("expected three different system call sites")
    edits = []
    for i, call in enumerate(calls):
        if (not 0 < call.pc <= 0xffffffff or call.pc & 1 or
                not all(re.fullmatch(r"[a-zA-Z_]\w*", n, re.ASCII)
                        for n in (call.caller, call.callee)) or
                (i and calls[i - 1].callee != call.caller)):
            raise ValueError("invalid system return chain")
        start, body = _locate_symbol(source, call.caller, False)
        statement = f"        c.pc = 0x{call.pc:08x}u; {call.callee}(c, m);"
        if (_digest(body) != call.digest or body.count(statement) != 1
                or "deferred_rte_pending(" in body):
            raise ValueError(f"unverified system call at {call.pc:#010x}")
        pos = start + body.index(statement) + len(statement)
        nl = "\r\n" if "\r\n" in body else "\n"
        if not source.startswith(nl, pos):
            raise ValueError("unexpected code after system call")
        edits.append((pos, nl + "        if (::dream::sh4::deferred_rte_pending(c)) return;"))
    parts = []
    start = 0
    for offset, text in sorted(edits):
        parts.extend((source[start:offset], text))
        start = offset
    return "".join(parts) + source[start:]


# Only the expressions produced by FunctionEmitter::flush_cycles are supported.
# An unknown mode selects a constant, never an arbitrary adapter expression.
_CHARGE = re.compile(r"\bc\.cycles\s*\+=\s*([^;\n]*);")
_MODE = re.compile(r"\(\(c\.fpscr & FPSCR_(PR|SZ)\) \? ")
_NUMBER = re.compile(r"[1-9][0-9]{0,8}")
_BRANCH_COST = re.compile(r"if \((!?c\.t|taken)\) \{")


def _cost(text):
    def parse(pos, bits):
        number = _NUMBER.match(text, pos)
        if number:
            return number[0] + "u", number.end()
        mode = _MODE.match(text, pos)
        if not mode or mode[1] in bits:
            raise ValueError("unknown AOT cycle expression")
        bits = bits | {mode[1]}
        yes, pos = parse(mode.end(), bits)
        if not text.startswith(" : ", pos):
            raise ValueError("invalid AOT mode selection")
        no, pos = parse(pos + 3, bits)
        if not text.startswith(")", pos):
            raise ValueError("invalid AOT mode selection")
        return mode[0] + yes + " : " + no + ")", pos + 1

    value, end = parse(0, set())
    if end != len(text):
        raise ValueError("invalid AOT cycle expression")
    return value


def _charges(text, empty_ok=False):
    charges = [_cost(m[1]) for m in _CHARGE.finditer(text)]
    remaining = _CHARGE.sub("", text).replace("c.cycles >= c.next_event", "")
    if (not charges and not empty_ok) or "c.cycles" in remaining:
        raise ValueError("missing or unrecognized AOT timing")
    return charges


def _conditional_costs(region):
    # Preserve the distinction between a block charge and the taken penalty
    # emitted immediately after it, including SH-4 branches with delay slots.
    result = {}
    for i, m in enumerate(_CHARGE.finditer(region)):
        prefix = region[region.rfind("\n", 0, m.start()) + 1:m.start()].strip()
        if prefix:
            condition = _BRANCH_COST.fullmatch(prefix)
            if not condition:
                raise ValueError("unknown conditional charge")
            result[i] = condition[1]
    return result


def _clip_costs(region, costs):
    # Polygon branches directly back to the first test. The two textured
    # variants have a separate back edge and a separate short-strip jump.
    polygon = len(costs) == 43
    conditions = {1: "taken", 4: "taken", 6: "!c.t", 8: "!c.t", 10: "!c.t",
                  12: "!c.t", 16: "!c.t", 18: "!c.t", 22: "c.t", 25: "!c.t",
                  27: "c.t", 29: "!c.t", 31: "c.t", 33: "!c.t", 35: "!c.t",
                  39: "taken", 42: "c.t"}
    if polygon:
        conditions = {i - (i > 2) - (i > 40): v for i, v in conditions.items()}
    branches = re.findall(r"const bool taken = (!?c\.t);", region)
    expected = ["c.t", "!c.t", "!c.t"] if polygon else ["!c.t", "!c.t", "c.t"]
    if (len(costs) not in (43, 45) or _conditional_costs(region) != conditions or
            branches != expected or region.count("deliver_irq(c, m)") != 1):
        raise ValueError("unexpected 3D clip timing")
    # Align indices with the textured layout. Count >= 3. A fully rejected
    # window has two checks on A and one each on B and C. Positive q takes
    # a second comparison even when exactly on the plane.
    if polygon:
        costs = [*costs[:2], None, *costs[2:39], None, *costs[39:]]
    groups = ((0, 41, 42, 44), (3, 14, 15, 16, 21, 22, 24, 28, 32, 38),
              (4, 25), (5, 6, 26), (29,), (30,), (33,), (34, 35))
    result = [" + ".join(costs[i] for i in group) for group in groups]
    # Include the entry penalty in the single final-iteration slot.
    return result + ([costs[39], "0u"] if polygon else
                     [costs[40], costs[1] + " + " + costs[39]])


def _costs(region, tail, kind, fp0):
    costs = _charges(region, empty_ok=kind == "reserve")
    if kind in ("reserve", "strip", "command"):
        next_charge = _CHARGE.search(tail)
        if not next_charge:
            raise ValueError("missing translated tail charge")
        prefix = tail[:next_charge.end()]
        costs.extend(_charges(prefix))
        mode_region = region + prefix
    else:
        mode_region = region
    if any("fpscr" in v for v in costs):
        if fp0 or re.search(r"\b(?:fschg|frchg|fpchg|lds(?:\.l)? [^\n]+,fpscr)\b|"
                            r"c\.fpscr\s*(?:[=|&^]=|=(?!=))|write_fpscr\(", mode_region, re.I):
            raise ValueError("ambiguous FPSCR timing across mode change")
    if kind == "leaf":
        if (len(costs) != 1 or _conditional_costs(region) or
                re.search(r"\bgoto\b|\bcall_indirect\b", region)):
            raise ValueError("expected a straight-line leaf")
    elif kind == "strip":
        # The header branches to the last vertex, the ordinary stores jump back.
        # The original closing block still charges its own stores and finalizer.
        if (len(costs) != 4 or _conditional_costs(region) != {1: "c.t"} or
                region.count("goto L_") != 2 or
                "goto " + region.partition(":")[0] + ";" not in region):
            raise ValueError("unexpected vertex loop timing")
    elif kind == "flag":
        if len(costs) != 5 or _conditional_costs(region) != {1: "!c.t"}:
            raise ValueError("unexpected status leaf timing")
        costs = [costs[0] + " + " + costs[1], costs[4]]
    elif kind == "command":
        if (len(costs) != 10 or _conditional_costs(region) != {1: "!c.t", 4: "taken", 7: "taken"}
                or region.count("const bool taken = !c.t;") != 2):
            raise ValueError("unexpected command prefix timing")
        # Both early error branches are skipped. The last delayed branch
        # either pays its taken penalty or executes a cursor wrap store.
        costs = [costs[0] + " + " + costs[1], costs[3] + " + " + costs[4],
                 costs[6], costs[7], costs[8], costs[9]]
    elif kind == "clip3d":
        if not fp0:
            raise ValueError("3D clip requires fp0")
        costs = _clip_costs(region, costs)
    elif kind == "draw3d":
        # A far-clipped strip stays on AOT. Polygon has a second epilogue
        # for that exit only. The remaining branches select the parameter
        # header, optional color conversion and the vertex store width.
        if (not fp0 or len(costs) not in (24, 25) or
                _conditional_costs(region) != {2: "c.t", 4: "c.t", 10: "c.t", 15: "c.t"}):
            raise ValueError("unexpected 3D draw timing")
        groups = ((0,), (1, 3), (4, 7), (5,), (6,), (8,), (9, 10, 13),
                  (14,), (15,), (16, 17, 18), (19, 20, 21), (22,), (23,))
        costs = [" + ".join(costs[i] for i in group) for group in groups]
    elif kind == "kamui_copy":
        # Three alignment tests select the 8/4/2/1 byte loops. Each delayed
        # back edge already includes its slot. Keep the final RTS separate.
        if (len(costs) != 18 or _conditional_costs(region) !=
                {1: "!c.t", 7: "!c.t", 12: "!c.t"} or
                region.count("const bool taken = !c.t;") != 4 or
                region.count("deliver_irq(c, m)") != 4):
            raise ValueError("unexpected Kamui copy loop timing")
        paths = [((0, 2, 3), 4), ((0, 1, 6, 8), 9),
                 ((0, 1, 6, 7, 11, 13), 14), ((0, 1, 6, 7, 11, 12), 16)]
        costs = [v for prefix, loop in paths
                 for v in (" + ".join(costs[i] for i in prefix), costs[loop], costs[loop + 1])]
    elif kind not in ("blocks", "reserve"):
        raise ValueError("unknown SDK timing profile")
    if len(costs) > 16:
        raise ValueError("too many SDK cycle charges")
    return costs


def _reviewed(source, entry, digest, fp0):
    pos, body = _locate(source, entry, fp0)
    if _digest(body) != digest:
        raise ValueError("unverified translation")
    # Even a newly reviewed fingerprint cannot make a native shortcut emit
    # the translator's per-block, transfer and return trace callbacks.
    if "m.observer" in body or "trace_return(" in body:
        raise ValueError("instrumented translation must retain its trace callbacks")
    return pos, body


def _draw_costs(source, calls):
    """Capture the actual callees that a compound draw would bypass."""
    costs = []
    for entry, digest in (calls.solid, calls.solid_alpha, calls.texture,
                          calls.texture_alpha, calls.end, calls.color):
        _, body = _reviewed(source, entry, digest, False)
        charges = _charges(body)
        if any("fpscr" in c for c in charges):
            raise ValueError("unexpected mode-dependent draw callee")
        costs.append(charges)
    if [len(c) for c in costs] != [1, 1, 1, 1, 1, 9]:
        raise ValueError("unexpected draw callee timing")
    color = "::dream::native::timing::Path{" + ", ".join(costs[-1]) + "}"
    return color + ", " + ", ".join(c[0] for c in costs[:-1])


def _projection_return(body, entry, fp0):
    # Observe r0 after the call, including returns via the resume label,
    # before SHLL consumes the clip flag. Never instrument the child itself.
    call = f"fn_{entry:08x}(c, m);"
    match = re.search(r"        c\.pc = 0x([0-9a-f]{8})u; " + re.escape(call) +
                      r"\r?\n    \}\r?\n", body)
    if not match or body.count(call) != 1:
        raise ValueError("missing or ambiguous projection call")
    pc = int(match[1], 16) + 4
    nl = "\r\n" if "\r\n" in body else "\n"
    label = "" if fp0 else f"L_{pc:08x}:;{nl}"
    if not body.startswith(label + f"    // 0x{pc:08x}: shll r0{nl}", match.end()):
        raise ValueError("unexpected projection return site")
    return pc, match.end() + len(label)


def _projection_binding(source, site, pos, body, nl):
    target = site.projection
    if (not 0 <= target.entry <= 0xffffffff or target.entry & 1 or
            not re.fullmatch(r"[a-zA-Z_]\w*(?:::[a-zA-Z_]\w*)*", target.after, re.ASCII)):
        raise ValueError("invalid projection metadata")
    _, child = _reviewed(source, target.entry, target.digest, True)
    costs = _charges(child)
    if (len(costs) not in (9, 11) or any("fpscr" in c for c in costs) or
            _conditional_costs(child) != {2: "c.t", len(costs) - 3: "!c.t"}):
        raise ValueError("unexpected projection timing")
    resume_pos, resume = _reviewed(source, site.entry, target.resume_digest, False)
    pc, offset = _projection_return(body, target.entry, True)
    resume_pc, resume_offset = _projection_return(resume, target.entry, False)
    if pc != resume_pc:
        raise ValueError("mismatched projection return addresses")
    observe = f"    ::{target.after}(c, m);{nl}"
    return ", ".join(costs), [(pos + offset, observe), (resume_pos + resume_offset, observe)]


def _check_request_entry(prefix, site):
    # Only fall-through from the poll and resume dispatch may reach this hook.
    # Reject earlier labels, guest instructions and unknown prologues even when
    # an adapter supplies an updated digest.
    lines = prefix.splitlines()[1:]
    if site.fp0 and lines[:1] == ["    constexpr std::uint32_t resume_pc = 0;"]:
        lines = lines[1:]
    if lines[:1] == ["    [[maybe_unused]] const std::uint32_t entry_pr = c.pr;"]:
        lines = lines[1:]
    pc = ("" if site.fp0 else "resume_pc ? resume_pc : ") + f"0x{site.entry:08x}u"
    poll = "    if (c.cycles >= c.next_event) "
    if not lines or lines[0] not in (poll + "deliver_irq(c, m);",
                                     poll + f"{{ c.pc = {pc}; deliver_irq(c, m); }}"):
        raise ValueError("missing or unsupported SDK entry poll")
    dispatch = "\n".join(lines[1:])
    if site.fp0:
        if dispatch:
            raise ValueError("unsupported SDK fp0 entry")
    elif not re.fullmatch(
            r"    if \(resume_pc\) (?:goto L_[0-9a-f]{8};|\{\n"
            r"        switch \(resume_pc\) \{\n"
            r"(?:            case 0x([0-9a-f]{8})u: goto L_\1;\n)+"
            r"            default: resume_miss\(c, m, resume_pc\); return;\n"
            r"        \}\n    \})", dispatch):
        raise ValueError("unsupported SDK resume dispatch")


def _insertions(source, site):
    pos, body = _reviewed(source, site.entry, site.digest, site.fp0)
    if not (0 <= site.entry <= 0xffffffff) or site.entry & 1:
        raise ValueError("invalid SDK entry")
    if not re.fullmatch(r"[a-zA-Z_]\w*(?:::[a-zA-Z_]\w*)*", site.handler, re.ASCII):
        raise ValueError("invalid C++ handler")
    nl = "\r\n" if "\r\n" in body else "\n"
    leaf = isinstance(site, Leaf)
    request = isinstance(site, Request)
    observers = []
    if not request and site.timing == "draw3d":
        if not leaf or site.projection is None or site.draw_callees is None:
            raise ValueError("incomplete 3D draw binding")
    elif not request and site.timing == "clip3d" and not leaf:
        raise ValueError("3D clip requires whole entry")
    elif not request and site.timing == "kamui_copy" and (not leaf or site.fp0):
        raise ValueError("Kamui copy requires a whole resumable entry")
    elif leaf and site.projection is not None:
        raise ValueError("projection requires 3D draw timing")
    scan = isinstance(site, TaskScan)
    copy = isinstance(site, ShcCopy)
    entry = site.entry if leaf or request or scan or copy else site.start
    if site.fp0 and entry == site.entry and f"\nL_{entry:08x}:" not in body:
        start = body.index(f"\n    // block 0x{entry:08x} ") + 1
    else:
        start = body.index(f"\nL_{entry:08x}:") + 1
    guard = "!resume_pc" if not site.fp0 else "!(c.fpscr & (FPSCR_PR | FPSCR_SZ))"
    if request:
        _check_request_entry(body[:start], site)
        return [(pos + start, f"    if ({guard}) ::{site.handler}(c, m);{nl}")]
    if copy:
        _check_request_entry(body[:start], site)
        if type(site.odd) is not bool or type(site.table) is not int:
            raise ValueError("invalid SHC copy metadata")
        table = site.table
        if (not 0 < table <= 0xffffffff - 67 or table & 3 or
                table != entry + (0x54 if site.odd else 0x60)):
            raise ValueError("unexpected SHC table or parity")
        if _charges(body) != ["8u"] + ["2u"] * 15 + ["1u", "3u"]:
            raise ValueError("unexpected SHC copy timing")
        first = body[start:].split("L_", 2)[1]
        for step in ("c.r[15] -= 4; m.write32(c.r[15], c.r[3]);",
                     f"c.r[3] = 0x{table:08x}u;", "c.r[3] = m.read32(c.r[3] + c.r[0]);",
                     f"c.r[{3 if site.odd else 0}] = m.read32(c.r[2] + c.r[0]);"):
            if step not in first:
                raise ValueError("unexpected SHC copy setup")
            first = first.split(step, 1)[1]
        odd = "true" if site.odd else "false"
        return [(pos + start, f"    if (!resume_pc && ::{site.handler}(c, m, "
                              f"0x{table:08x}u, {odd})) return;{nl}")]
    if scan:
        _check_request_entry(body[:start], site)
        if site.fp0 or site.kind not in ("Task02", "Task3", "Task4"):
            raise ValueError("unsupported task scan")
        indexed = site.kind == "Task02"
        offset = {"Task02": 0, "Task3": 384, "Task4": 512}[site.kind]
        base = site.table_base
        literal = f"c.r[{2 if indexed else 3}] = 0x{base + offset:08x}u;"
        if not 0 < base <= 0xffffffff - 639 or base & 3 or body.count(literal) != 1:
            raise ValueError("wrong task table")
        # Costs include the two taken branches and the nonempty callback path.
        # Refuse later timing models even if an adapter updates its body hash.
        costs = [7, 17 if indexed else 11, 1, 2, 9, 4, 4, 4, 1, 7]
        if _charges(body) != [f"{cost}u" for cost in costs]:
            raise ValueError("unexpected task scan timing")
        kind = f"::dream::native::system::ScanKind::{site.kind}"
        return [(pos + start, f"    if (!resume_pc && ::{site.handler}(c, m, "
                              f"0x{base:08x}u, {kind})) return;{nl}")]
    if leaf:
        if not site.timing:
            raise ValueError("missing SDK leaf timing")
        tail = len(body)
        action = "return;"
    else:
        if (not site.entry <= site.start < site.tail <= 0xffffffff or
                (site.start | site.tail) & 1):
            raise ValueError("invalid fragment bounds")
        tail = body.index(f"\n    // 0x{site.tail:08x}: ", start) + 1
        label = f"native_tail_{site.entry:08x}_{site.tail:08x}"
        action = f"goto {label};"
    if site.timing:
        # Keep labels outside this scope. Guest branches and IRQ resumptions
        # directly reach the original label and never re-run the helper.
        costs = _costs(body[start:tail], body[tail:], site.timing, site.fp0)
        path = "::dream::native::timing::Path"
        storage = "const" if any("fpscr" in v for v in costs) else "static constexpr"
        setup = ""
        args = "c, m, sdk_path"
        if leaf and site.draw_callees is not None:
            if site.timing not in ("blocks", "draw3d") or len(costs) not in (1, 8, 13):
                raise ValueError("unexpected compound draw path")
            init = _draw_costs(source, site.draw_callees)
            setup = f"        static constexpr ::dream::native::ninja::DrawCalls sdk_calls{{{init}}};{nl}"
            args += ", sdk_calls"
            if site.projection is not None:
                init, observers = _projection_binding(source, site, pos, body, nl)
                setup += f"        static constexpr {path} sdk_projection{{{init}}};{nl}"
                args += ", sdk_projection"
        jump = (f"    if ({guard}) {{{nl}"
                f"        {storage} {path} sdk_path{{{', '.join(costs)}}};{nl}"
                f"{setup}        if (::{site.handler}({args})) {action}{nl}"
                f"    }}{nl}")
    else:
        # Preserve the original two-argument hook's insertion point.
        if site.fp0:
            raise ValueError("missing SDK fp0 timing")
        if site.entry == site.start:
            start = body.index("\n", start) + 1
        jump = f"    if (!resume_pc && ::{site.handler}(c, m)) {action}{nl}"
    if leaf:
        return [(pos + start, jump), *observers]
    return [(pos + start, jump), (pos + tail, label + ":;" + nl)]


def bind(source, sites, *, strict=False):
    """Allow one Request and one replacement per independently reviewed body."""
    seen = set()
    insertions = []
    for site in sites:
        request = isinstance(site, Request)
        key = (site.entry, site.fp0, request)
        if key in seen:
            raise ValueError(f"duplicate SDK entry {site.entry:#010x}")
        seen.add(key)
        try:
            # At the same offset, observe before any replacement can return.
            for offset, text in _insertions(source, site):
                insertions.append((offset, not request, text))
        except ValueError as err:
            if strict:
                raise
            warnings.warn(f"SDK {site.entry:#010x} kept on AOT: {err}", stacklevel=2)
    if not insertions:
        return source
    # The unsplit translation can span hundreds of MB. Copy it once per batch.
    result = []
    start = 0
    for offset, _, text in sorted(insertions):
        result.extend((source[start:offset], text))
        start = offset
    result.append(source[start:])
    return "".join(result)
