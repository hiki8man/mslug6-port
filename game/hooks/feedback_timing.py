"""Identify coupled pre-motion feedback. Leave input, movement and hit tests live."""
import re

from task_timing import _FN, _INS, _MOTION, _POLAR, _STACK, _workspace

_LITERAL = re.compile(r"    c\.r\[\d+\] = (?:static_cast<std::uint32_t>\()?([0-9]+|0x[0-9a-f]+)u?\)?;")
_INDIRECT = re.compile(r"@\((\d+|r0),(r\d+)\)")


def _normalized(source, inst):
    op = inst[2]
    if op.startswith(("mov.w 0x", "mov.l 0x")):
        literal = _LITERAL.match(source, inst.end())
        if literal:
            return op[:6] + "#" + literal[1] + op[op.index(","):]
    return op


def _expr(ops, start, task, work):
    # Recover the three read-modify-writes in one straight-line block. Model
    # spilled temporaries, but leave persistent fields symbolic even after a
    # write: later reads refer to their updated value, not the old value.
    regs, stack = {}, {task: "task", work: "work"}
    stores = []

    def address(arg):
        if arg == "@r15":
            return arg
        m = _INDIRECT.fullmatch(arg)
        if not m:
            return None
        if m[2] == "r15":
            return arg
        base = regs.get(m[2])
        off = regs.get("r0") if m[1] == "r0" else int(m[1])
        if base is not None and isinstance(off, int):
            return base, off

    for i in range(start, min(start + 80, len(ops))):
        op = ops[i]
        if op.startswith("shar "):
            reg = op[5:]
            regs[reg] = (">>", regs.get(reg), 1)
            continue
        parts = op.split(" ", 1)
        if len(parts) != 2 or "," not in parts[1]:
            return
        code, args = parts
        if args.startswith("@"):
            a, b = args.rsplit(",", 1)
        else:
            a, b = args.split(",", 1)
        if code in ("mov", "mov.w") and re.fullmatch(r"#-?\d+", a):
            regs[b] = int(a[1:])
        elif code == "mov.l" and a.startswith("@"):
            loc = address(a)
            if loc is None:
                return
            regs[b] = stack.get(loc, loc)
        elif code == "mov.l" and b.startswith("@"):
            loc = address(b)
            if loc is None or a not in regs:
                return
            if isinstance(loc, str):
                if loc in (task, work):
                    return
                stack[loc] = regs[a]
            else:
                stores.append((i, loc, regs[a]))
                if len(stores) == 3:
                    return stores
        elif code in ("add", "sub", "shad") and a in regs and b in regs:
            regs[b] = (code, regs[b], regs[a])
        else:
            return


def _feedback(ops, task, work):
    # v += ((target - v) >> k) + pulse
    # integral += pulse
    # pulse += ((-integral >> 2) - pulse) >> 1
    for i, op in enumerate(ops):
        if not op.startswith("shad ") or i < 8 or not ops[i-8].startswith("mov.l " + task + ","):
            continue
        stores = _expr(ops, i-8, task, work)
        if not stores:
            continue
        (s, vel, a), (t, integral, b), (u, pulse, c) = stores
        if (vel not in ((("task", 136), 8), (("task", 136), 12))
                or pulse[0] != "work" or integral[0] != "work" or pulse == integral
                or b != ("add", integral, pulse)):
            continue
        spring = (">>", (">>", ("sub", 0, integral), 1), 1)
        if c != ("add", pulse, (">>", ("sub", spring, pulse), 1)):
            continue
        target = re.fullmatch(r"mov\.l " + _STACK + r",r\d+", ops[i-4])
        shift = re.fullmatch(r"mov #-(\d+),r\d+", ops[i-1])
        if target and shift and 0 < int(shift[1]) < 32:
            err = ("shad", ("sub", target[1], vel), -int(shift[1]))
            if a == ("add", vel, ("add", err, pulse)):
                yield s, t, u


_RNG = "fn_8c05bb30(c, m);"


def _word_add(ops, work, i):
    # work[offset] += signed local, including 16-bit wraparound.
    if i < 6 or ops[i-6] != f"mov.l {work},r3":
        return None
    offset = re.fullmatch(r"mov #(\d+),r0", ops[i-5])
    if (not offset or ops[i-4] != "add r0,r3" or not re.fullmatch(r"mov\.w " + _STACK + ",r0", ops[i-3])
            or ops[i-2:i+1] != ["mov.w @r3,r2", "add r0,r2", "mov.w r2,@r3"]):
        return None
    return int(offset[1])


def _steering(ops, ins, task, work):
    # The first RNG call perturbs the desired direction only if the target
    # query was empty. The second adds speed before converting the current
    # angle to a Cartesian velocity. Match the linked controller, never
    # isolated RNG calls, sprite rotations or steering writes.
    calls = [i for i, op in enumerate(ops) if i and op.startswith("jsr @")]
    rng = [i for i in calls if ops[i-1] == "mov.l #0x8c05bb30," + ops[i][5:]]
    polar = [i for i in calls if ops[i-1] == "mov.l #0x8c0b5034," + ops[i][5:]]
    if len(rng) != 2 or len(polar) != 1:
        return
    a, b = rng
    p = polar[0]
    if (a < 14 or b - a < 20 or p - b < 25 or [i for i in calls if a <= i <= p] != [a, b, p]
            or "bt " + ins[a-1][1] not in ops[max(0, a-25):a-3]):
        return
    # Find both signed accumulator updates, regardless of how tightly
    # their intermediate subtractions and shifts were packed.
    sums = [(i, off) for i in range(a+7, b) if (off := _word_add(ops, work, i))]
    if len(sums) != 2:
        return
    (u, desired), (v, rate) = sums
    if (desired == rate or ops[a-2] != "bra " + ins[u-6][1]
            or not re.fullmatch(r"and r\d+,r0", ops[a+2])
            or ops[a-5:a-2] != ["or r0,r1", f"mov #{desired},r0", "mov.w r1,@(r0,r3)"]
            or f"mov.l {work},r3" not in ops[a-14:a-5]
            or ops[u+1:u+4] != [f"mov.l {work},r0", f"mov #{desired},r1", "mov.w @(r0,r1),r0"]):
        return
    if (ops[u+4:v].count("sub r3,r0") != 2 or ops[u+4:v].count("shar r0") != 3
            or not any(ops[k:k+3] == [f"mov.l {work},r3", f"mov #{rate},r0", "mov.w @(r0,r3),r3"]
                       for k in range(u+4, v-6))
            or ops[v+1:v+8] != [f"mov.l {work},r3", f"mov.l {work},r2",
                                 f"mov #{rate},r0", "mov.w @(r0,r2),r2",
                                 "mov.w @r3,r0", "add r2,r0", "mov.w r0,@r3"]):
        return
    # Accumulate a masked random delta, wrap at the cap and use the same
    # speed local and the high byte of the angle for the polar conversion.
    speed = re.fullmatch(r"mov\.l r0," + _STACK, ops[b+4])
    if (not speed or not re.fullmatch(r"and r\d+,r0", ops[b+3])
            or ops[b+5:b+11] != [f"mov.l {task},r3", "mov.w #160,r0",
                                 "mov.l @(r0,r3),r3", f"mov.l {speed[1]},r1",
                                 "add r3,r1", f"mov.l r1,{speed[1]}"]
            or ops[b+12:b+14] != ["cmp/hs r3,r1", "bf " + ins[b+16][1]]
            or ops[b+15:b+20] != [f"mov.l r3,{speed[1]}", f"mov.l {task},r2", f"mov.l {speed[1]},r3",
                                  "mov.w #160,r0", "mov.l r3,@(r0,r2)"]
            or ops[p-6:p-1] != [f"mov.l {work},r5", "mov.w @r5,r5", "extu.w r5,r5",
                                "shlr8 r5", f"mov.l {speed[1]},r4"]):
        return
    yield 11, (a-3, a, u, v, v+7, b, b+19)


def _update_sites(source, instructions, ops, task, work):
    for sites in _feedback(ops, task, work):
        yield 10, sites
    if (source.find(_POLAR, instructions[0].start(), instructions[-1].end()) >= 0
            and source.find(_RNG, instructions[0].start(), instructions[-1].end()) >= 0):
        yield from _steering(ops, instructions, task, work)


def _gate(source, ns, ins, ops, task, kind, sites):
    # Use the actual position on all writes so that a pending half-sweep
    # delays the entire group, including the two optional random draws.
    offset = 0 if task == "@r15" else int(task[2:].split(",")[0])
    pos = f"m.read32(m.read32(c.r[15] + {offset}u) + 0x88u)"
    edits = {}
    for i in sites:
        allow = (f"!{ns}combat_active() || "
                 f"{ns}phys_inline_accel_allow(m, {ins[i][1]}u, {kind}u, 0u, {pos}, 0u)")
        at = ins[i].end()
        if ops[i].startswith("jsr "):
            # Keep the return label, resume table, delay slot and caller's
            # cycle accounting. A skipped RNG draw supplies a dead zero.
            at = source.find(_RNG, at, ins[i+1].start())
            if at < 0 or not source.endswith(f"c.pc = {ins[i][1]}u; ", 0, at):
                return {}
            edits[at] = f"if ({allow}) "
            edits[at + len(_RNG)] = " else c.r[0] = 0u;"
        elif source.startswith("    m.write", at):
            edits[at] = f"    if ({allow})\n    "
        else:
            return {}
    return edits


def apply(source, ns):
    edits = {}
    for fn in _FN.finditer(source):
        end = source.find("\n}", fn.end())
        if (end < 0 or not any(source.find(call, fn.end(), end) >= 0 for call in _MOTION)
                or source.find("static_cast<std::uint32_t>(176);", fn.end(), end) < 0):
            continue
        ins = list(_INS.finditer(source, fn.end(), end))
        ops = [_normalized(source, inst) for inst in ins]
        work = _workspace(ops + [""] * 3)
        task = next((op[9:] for op in ops[:16] if op.startswith("mov.l r4,@")), None)
        if not task or not re.fullmatch(_STACK, task) or not work or work == task:
            continue
        for kind, sites in _update_sites(source, ins, ops, task, work):
            if not any(source.find(call, ins[sites[-1]].end(), end) >= 0 for call in _MOTION):
                continue
            edits.update(_gate(source, ns, ins, ops, task, kind, sites))
    result, last = [], 0
    for at in sorted(edits):
        result.extend((source[last:at], edits[at]))
        last = at
    result.append(source[last:])
    return "".join(result)
