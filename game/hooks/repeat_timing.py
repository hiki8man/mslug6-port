"""Gate private task timers without skipping the task's per-frame work."""
import re
from collections import Counter

import motion_timing as motion
import task_timing as task

_ENTRY = re.compile(r"^static void \w+__resume\([^\n]+\) \{$", re.M)
_STORE = re.compile(r"    m\.write(?:8|16)\((c\.r\[\d+\](?: \+ (?:\d+u|c\.r\[\d+\]))?), ")


def _decrement(ops, load, i):
    _, width, _, addr, reg = load
    return ops[i+1:i+3] == [f"add #-1,{reg}", f"mov.{width} {reg},{addr}"]


def _next_callback(ops, j):
    # A store to the saved first argument's next callback. Keep the literal
    # pool reference, not the temporary register, when comparing exits.
    arg = re.fullmatch(r"mov.l " + task._STACK + r",(r\d+)", ops[j])
    fn = re.fullmatch(r"mov.l (0x[0-9a-f]+),(r\d+)", ops[j+1])
    if (arg and fn and arg[2] != fn[2] and "mov.l r4," + arg[1] in ops[:18]
            and ops[j+2] == f"mov.l {fn[2]},@(8,{arg[2]})"):
        return arg[1], fn[1]
    return None


def _zero_callback(ops, pcs, loads, i):
    # if (ticks && !--ticks) task->next = finish. Require a second,
    # independent exit to the same callback (e.g. contact). Leave that
    # exit, the reload, and both conditional branches at native frequency.
    start, width, offset, _, _ = loads[i]
    check = start - 3
    if check not in loads or loads[check][1:3] != (width, offset):
        return False
    test = loads[check][-1]
    for k in (i+4, i+5):
        if (k+6 >= len(pcs) or k not in loads
                or loads[k][:3] != (i+3, width, offset)):
            continue
        reg = loads[k][-1]
        end = pcs[k+6]
        if (ops[check+1:start] != [f"tst {test},{test}", f"bt {end:#x}"]
                or ops[k+1:k+3] != [f"tst {reg},{reg}", f"bf {end:#x}"]):
            continue
        callback = _next_callback(ops, k+3)
        if callback and any(_next_callback(ops, j) == callback for j in range(check-2)):
            return True
    return False


def _signed_destroy(ops, pcs, i, width, reg):
    # A signed counter reaches zero, invokes a single task finalizer and
    # returns. Do not intercept periodic events or calls with more work.
    if i+11 >= len(pcs) or ops[i+3:i+6] != [
            f"exts.{width} {reg},{reg}", f"tst {reg},{reg}", f"bf {pcs[i+9]:#x}"]:
        return False
    arg = re.fullmatch(r"mov.l " + task._STACK + r",r4", ops[i+6])
    fn = re.fullmatch(r"mov.l 0x[0-9a-f]+,(r[123])", ops[i+7])
    return (arg and fn and "mov.l r4," + arg[1] in ops[:18]
            and ops[i+8] == "jsr @" + fn[1]
            and re.fullmatch(r"add #\d+,r15", ops[i+9])
            and ops[i+10:i+12] == ["lds.l @r15+,pr", "rts"])


def _phase_events(ops, pcs, slot):
    # uint8 phase -= step. The unsigned OLD byte crossing below step
    # emits a child. Only accept a tail event with a dead step register.
    for i, (_, width, offset, _, value) in task._loads(ops, slot).items():
        if width != "b" or value != "r0" or i+16 >= len(pcs):
            continue
        saved = re.fullmatch(r"mov\.b r0,(@\(\d+,r15\))", ops[i+1])
        base = re.fullmatch(r"mov\.l " + re.escape(slot) + r",(r[123])", ops[i+2])
        step = re.fullmatch(r"mov\.w 0x[0-9a-f]+,(r[123])", ops[i+3])
        if not saved or not base or not step or base[1] == step[1]:
            continue
        addr = f"@({offset},{base[1]})"
        if ops[i+4:i+12] != [
                f"mov.b {addr},r0", f"sub {step[1]},r0", f"mov.b r0,{addr}",
                f"bra {pcs[i+8]:#x}", f"mov.b {saved[1]},r0", "extu.b r0,r0",
                f"cmp/ge {step[1]},r0", f"bt {pcs[i+14]:#x}"]:
            continue
        arg = re.fullmatch(r"mov\.l " + task._STACK + r",r4", ops[i+12])
        if (arg and "mov.l r4," + arg[1] in ops[:18] and ops[i+13].startswith("bsr ")
                and re.fullmatch(r"add #\d+,r15", ops[i+14])
                and ops[i+15:i+17] == ["lds.l @r15+,pr", "rts"]):
            yield i, base[1][1:], offset, step[1][1:]


def _cooldown(ops, pcs, loads, i):
    # Two paths share a field. Idle saturates at zero. Active counts through
    # zero before adding the period. Both waiting paths join at the same PC.
    _, width, offset, _, reg = loads[i]
    if (i < 12 or i+7 >= len(pcs) or ops[i+5] != f"bf {pcs[i+7]:#x}"
            or not ops[i+6].startswith("bra ") or ops[i-5] != ops[i+6]):
        return None
    idle, check = i-8, i-12
    if not all(j in loads and loads[j][1:3] == (width, offset) for j in (idle, check)):
        return None
    test = loads[check][4]
    if (ops[check+1:check+3] != [f"tst {test},{test}", f"bt {pcs[idle+3]:#x}"]
            or not _decrement(ops, loads[idle], idle)):
        return None
    # The compiler retains the destination base while loading the period
    # from a second field, then emits a read/add/write to the original field.
    if loads[i][0] != i-1:
        return None
    slot = ops[i-1].rsplit(",", 1)[0]
    for j, (start, size, other, _, value) in loads.items():
        if (not i+7 < j < i+40 or size != width or other == offset
                or j+4 >= len(pcs) or pcs[j+4] >= int(ops[i+6].split()[1], 16)):
            continue
        dest = re.fullmatch(re.escape(slot) + r",(r\d+)", ops[start-1])
        tmp = re.fullmatch(f"mov {value},(r\\d+)", ops[j+1])
        if dest and tmp:
            addr = f"@({offset},{dest[1]})"
            if ops[j+2:j+5] == [f"mov.{width} {addr},{reg}", f"add {tmp[1]},{reg}",
                                 f"mov.{width} {reg},{addr}"]:
                return idle
    return None


def _burst_delay(ops, pcs, slot, i, offset):
    # A separate one-shot delay is armed on the input edge. On expiry,
    # clamp to zero and reload the pending count from a different field.
    # Require the edge path to arm the exact same field and queue.
    if i < 15 or i+15 >= len(pcs) or not ops[i+5].startswith("bt "):
        return False
    queue = ops[i+13]
    return (ops[i+6:i+12] == [f"mov.l {slot},r2", "mov #0,r3", f"mov #{offset},r0",
                              "mov.b r3,@(r0,r2)", f"mov.l {slot},r2", f"mov.l {slot},r0"]
            and re.fullmatch(r"mov.b @\(\d+,r0\),r0", ops[i+12])
            and re.fullmatch(r"mov.b r0,@\(\d+,r2\)", queue)
            and ops[i+14] == "mov #1,r3"
            and int(ops[i+5][3:], 16) > pcs[i+14]
            and any(ops[j] == ops[i+12] and ops[j+1] == queue
                    and ops[j+2] == f"mov.l {slot},r3"
                    and re.fullmatch(r"mov #[1-9]\d*,r2", ops[j+3])
                    and ops[j+4:j+6] == [f"mov #{offset},r0", "mov.b r2,@(r0,r3)"]
                    for j in range(max(0, i-28), i-5)))


def _sites(ops, pcs, slot):
    loads = task._loads(ops, slot)
    back = [(int(op.split()[1], 16), pc) for pc, op in zip(pcs, ops)
            if op.startswith(("bra 0x", "bt 0x", "bf 0x", "bt/s 0x", "bf/s 0x"))]
    for i, load in loads.items():
        _, width, offset, _, reg = load
        if (i+5 >= len(pcs) or not _decrement(ops, load, i)
                or any(lo <= pcs[i] <= hi for lo, hi in back)):
            continue
        if motion.shared_wait(ops, pcs, loads, i):
            yield "shared_wait", i, pcs[i+1], None
            continue
        if ops[i+3:i+5] == [f"exts.{width} {reg},{reg}", f"cmp/pz {reg}"]:
            if width == "b" and _burst_delay(ops, pcs, slot, i, offset):
                yield "burst", i, pcs[i+1], True
            idle = _cooldown(ops, pcs, loads, i)
            if idle is not None and not any(lo <= pcs[idle] <= hi for lo, hi in back):
                yield "idle", idle, pcs[idle+1], None
                yield "active", i, pcs[idle+1], True
            # On expiry assign the task's next callback. Other checks on the
            # same frame (collision, range, etc.) may independently do this.
            if i+9 >= len(pcs) or ops[i+5] != f"bt {pcs[i+9]:#x}":
                continue
            if _next_callback(ops, i+6):
                yield "lifetime", i, pcs[i+1], True
        elif _signed_destroy(ops, pcs, i, width, reg):
            yield "signed_destroy", i, pcs[i+1], False
        elif _zero_callback(ops, pcs, loads, i):
            yield "zero_callback", i, pcs[i+1], None
        elif (i+14 < len(pcs) and ops[i+3:i+6] == [
                f"extu.{width} {reg},{reg}", f"tst {reg},{reg}", f"bf {pcs[i+14]:#x}"]):
            # Repeat event: reload this field with a positive constant, call
            # a single two-argument event, and rejoin the normal update.
            base = re.fullmatch("mov.l " + re.escape(slot) + r",(r\d+)", ops[i+6])
            value = re.fullmatch(r"mov #[1-9]\d*,(r\d+)", ops[i+7])
            target = re.fullmatch(r"mov.l 0x[0-9a-f]+,(r\d+)", ops[i+12])
            if (base and value and target and len({"r0", base[1], value[1]}) == 3
                    and ops[i+8:i+11] == [f"mov #{offset},r0",
                                           f"mov.{width} {value[1]},@(r0,{base[1]})", "mov #0,r5"]
                    and re.fullmatch(r"mov\.[wl] 0x[0-9a-f]+,r4", ops[i+11])
                    and ops[i+13] == "jsr @" + target[1]):
                yield "repeat", i, pcs[i+1], False


def apply(source, ns):
    counts = Counter()
    edits = []
    for fn in _ENTRY.finditer(source):
        start = fn.end()
        end = source.find("\n}", start)
        if (end < 0 or (source.find(": add #-1,", start, end) < 0
                        and source.find(": sub r", start, end) < 0)
                or source.find("static_cast<std::uint32_t>(176);", start, end) < 0):
            continue
        ins = list(task._INS.finditer(source, start, end+1))
        ops = [m[2] for m in ins] + [""] * 16
        for j, m in enumerate(ins[:18]):
            if source.startswith("    c.r[0] = static_cast<std::uint32_t>(176);", m.end()):
                ops[j] = "mov.w #176,r0"
        slot = task._workspace(ops)
        if not slot:
            continue
        pcs = [int(m[1], 16) for m in ins]
        for i, base, offset, reg in _phase_events(ops, pcs, slot):
            literal = re.match(rf"    c\.r\[{reg}\] = static_cast<std::uint32_t>\((\d+)\);",
                               source[ins[i+3].end():ins[i+3].end()+100])
            at = ins[i+5].end()
            if (not literal or not 0 < int(literal[1]) < 256
                    or not source.startswith(f"    c.r[0] -= c.r[{reg}];", at)
                    or "nop (delay slot)" not in source[ins[i+7].end():ins[i+8].start()]):
                continue
            # Zero step preserves the byte and guarantees old >= step, so
            # the existing branch skips emission without a second lookup.
            edits.append((at, at, f"    if ({ns}hold_private_clock(c.r[{base}] + {offset}u, "
                                    f"{ins[i+5][1]}u)) c.r[{reg}] = 0u;\n"))
            counts["phase_event"] += 1
        rejected = set()
        pending = []
        for kind, i, site, waiting in _sites(ops, pcs, slot):
            begin = ins[i+1].end()
            store = ins[i+2].end()
            stop = source.index("\n", store)+1 if waiting is None else ins[i+5].start()
            code = source[begin:stop]
            address = _STORE.match(source, store)
            if (not address or not code.startswith("    c.r[") or "c.cycles" in code
                    or "\nL_" in code or "if (" in code):
                rejected.add(site)
                continue
            # Avoid introducing locals across resume labels. Leave the real
            # SH-4 branch, cycle accounting and subsequent work untouched.
            clock = ("hold_lifetime_clock" if kind in ("signed_destroy", "zero_callback")
                     else "hold_private_clock")
            block = f"    if (!{ns}{clock}({address[1]}, {site:#x}u)) {{\n"
            block += "".join("    " + line for line in code.splitlines(True)) + "    }"
            if waiting is not None:
                block += " else {\n        c.t = " + str(waiting).lower() + ";\n    }"
            # VULCAN FIX shares the expiry branch with the queue refill. Match
            # its stack flag and both target-angle stores before preserving it.
            if (kind == "burst" and i + 26 < len(pcs)
                    and ops[i-2:i+1] == [f"mov.l {slot},r3", "mov #29,r0", "mov.b @(r0,r3),r2"]
                    and ops[i+5] == f"bt {pcs[i+26]:#x}"
                    and ops[i+14:i+26] == [
                        "mov #1,r3", "mov #34,r0", "mov.w r3,@(r0,r15)",
                        f"mov.l {slot},r2", f"mov.l {slot},r0", "mov.w @(16,r0),r0",
                        "mov.w r0,@(22,r2)", f"mov.l {slot},r3", "mov.w @(16,r3),r0",
                        "mov r15,r1", "add #38,r1", "mov.w r0,@r1"]):
                block += f"\n    {ns}maintain_vulcan_lock(c, m);"
                counts["vulcan_lock"] += 1
            pending.append((site, kind, begin, stop, block + "\n"))
        # A change to either side of a shared cooldown disqualifies both.
        for site, kind, begin, stop, block in pending:
            if site not in rejected:
                edits.append((begin, stop, block))
                counts[kind] += 1
    chunks = []
    cursor = 0
    for begin, end, block in sorted(edits):
        chunks.extend((source[cursor:begin], block))
        cursor = end
    chunks.append(source[cursor:])
    print("private task clocks:", dict(counts))
    return "".join(chunks)
