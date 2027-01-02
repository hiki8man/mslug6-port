"""Recognize task clocks and script displacements in the MS6 translation.

P3-F matches data paths. P3-K additionally checks known shared item updates
against their translated instruction shapes. Both are combat-only.
"""
import re
from collections import Counter

import motion_timing as motion

_FN = re.compile(r"^static void fn_(8c[0-9a-f]{6})__resume\([^\n]+\) \{$", re.M)
_INS = re.compile(r"^    // (0x8c[0-9a-f]{6}): ([^\n]+)\n", re.M)
_STACK = r"(@(?:r15|\(\d+,r15\)))"
_POLAR = "fn_8c0b5034(c, m);"
_MOTION = ("fn_8c073ad6(c, m);", "fn_8c06d1fe(c, m);", "fn_8c073c54(c, m);")


def _workspace(ops):
    # Follow the saved first argument through task->work (+0xB0) into a
    # local. Avoid interpreting counters on the stack as per-task clocks.
    for i, op in enumerate(ops[:18]):
        if i < 2 or op != "mov.w #176,r0":
            continue
        arg = re.fullmatch(r"mov.l " + _STACK + r",(r\d+)", ops[i-1])
        if not arg or "mov.l r4," + arg[1] not in ops[:i]:
            continue
        load = re.fullmatch(r"mov.l @\(r0," + arg[2] + r"\),(r\d+)", ops[i+1])
        if load:
            save = re.fullmatch("mov.l " + load[1] + "," + _STACK, ops[i+2])
            if save:
                return save[1]
    return None


def _loads(ops, slot):
    # Map load index -> (start of address computation, width, offset, address, value register).
    result = {}
    for i, op in enumerate(ops):
        if not op.startswith("mov.l " + slot + ","):
            continue
        base = op.split(",")[-1]
        j = i + 1
        index = re.fullmatch(r"mov #(\d+),(r\d+)", ops[j])
        if index:
            j += 1
        load = re.fullmatch(r"mov\.([bw]) (@(?:r\d+|\((?:r0|\d+),r\d+\))),(r\d+)", ops[j])
        if not load:
            continue
        addr = load[2]
        if index:
            # SH-4 always uses r0 as the index. The compiler can place
            # either the pointer or the immediate offset in that register.
            if base == index[2] or "r0" not in (base, index[2]):
                continue
            other = base if index[2] == "r0" else index[2]
            if addr != f"@(r0,{other})":
                continue
            offset = int(index[1])
        elif addr == "@" + base:
            offset = 0
        elif addr.endswith("," + base + ")") and addr[2].isdigit():
            offset = int(addr[2:].split(",")[0])
        else:
            continue
        result[j] = (i, load[1], offset, addr, load[3])
    return result


def _resets_field(ops, slot, width, offset, begin, end):
    # Accept work[offset] = value and *(work + offset) = value. In both
    # shapes require a fresh load of the same workspace and no other calls.
    for j in range(begin, end):
        index = re.fullmatch(rf"mov #{offset},(r\d+)", ops[j])
        if not index:
            continue
        near = ops[max(begin, j-2):j]
        store = re.fullmatch(rf"mov\.{width} r\d+,@\(r0,(r\d+)\)", ops[j+1])
        if store and index[1] == "r0" and "mov.l " + slot + "," + store[1] in near:
            return True
        add = re.fullmatch(r"add (r\d+)," + index[1], ops[j+1])
        if (add and "mov.l " + slot + "," + add[1] in near
                and re.fullmatch(rf"mov\.{width} r\d+,@{index[1]}", ops[j+2])):
            return True
    return False


def _timer_sites(ops, pcs, loads, slot):
    """Return (kind, decrement, branch, T value on the non-advancing pass).

    Suppress both the decrement and the expiry path. The existing SH-4
    branch then executes the ordinary waiting continuation with its original
    call/return and register handling. Never suppress counts in a loop.
    """
    for i, (start, width, offset, addr, reg) in loads.items():
        if ops[i+1:i+3] != [f"add #-1,{reg}", f"mov.{width} {reg},{addr}"]:
            continue
        if any(re.fullmatch(r"b(?:t|f|ra)(?:/s)? 0x[0-9a-f]+", ops[j])
               and int(ops[j].split()[1], 16) <= pcs[i+2]
               for j in range(i+3, len(pcs))):
            continue

        # Test the same field before subtracting. Only accept a waiting
        # return or a reset/else/countdown diamond. Ammo decrements after
        # emitting a shot and loop counters must not match.
        for k in range(max(0, start-48), start-2):
            if k not in loads or loads[k][1:3] != (width, offset):
                continue
            test_reg = loads[k][-1]
            test, branch = ops[k+1:k+3]
            jump = re.fullmatch(r"(bt|bf) (0x[0-9a-f]+)", branch)
            if not jump:
                continue
            target = int(jump[2], 16)
            zero = test == f"tst {test_reg},{test_reg}"
            positive = test in (f"cmp/pl {test_reg}", f"cmp/pz {test_reg}")
            if (k+3 == start and target > pcs[i+2]
                    and (zero and jump[1] == 'bt' or positive and jump[1] == 'bf')
                    and ops[i+3] == 'mov #0,r0' and 'rts' in ops[i+4:i+10]):
                yield "wait", i+1, k+2, positive
                break
            if (zero and jump[1] == 'bf' and target == pcs[start]
                    and ops[start-1] == f"bra {pcs[i+3]:#x}"
                    and _resets_field(ops, slot, width, offset, k+3, start-1)):
                yield "reload", i+1, k+2, False
                break
        else:
            # Signed lifetime: --ticks; if (ticks < 0) { finish(); return; }
            for k in (i+4, i+5):
                if k not in loads or loads[k][:3] != (i+3, width, offset):
                    continue
                if (ops[k+1] == 'cmp/pz ' + loads[k][-1] and ops[k+2].startswith('bt ')
                        and int(ops[k+2][3:], 16) > pcs[k+2] and 'rts' in ops[k+3:k+11]
                        and any(op.startswith(('bsr ', 'jsr ')) for op in ops[k+3:k+7])):
                    yield "lifetime", i+1, k+2, True
                    break


def _collision_poll(ops, pcs, branch):
    """A zero wait can expose a continuous hurt-box query, not an event.

    Accept only a direct call returning the collision result to the caller.
    Other waits can create objects or advance the task and stay edge gated.
    """
    jump = re.fullmatch(r"bt (0x[0-9a-f]+)", ops[branch])
    if not jump or int(jump[1], 16) not in pcs:
        return False
    j = pcs.index(int(jump[1], 16))
    if not re.fullmatch(r"mov.l " + _STACK + ",r4", ops[j]):
        return False
    load = re.fullmatch(r"mov.l #0x8c0b2450,(r\d+)", ops[j+1])
    # _INS only visits top-level instructions. The jsr delay slot is
    # nested in its translated call block and checked below.
    return bool(load and ops[j+2] == "jsr @" + load[1]
                and re.fullmatch(r"add #\d+,r15", ops[j+3])
                and ops[j+4:j+6] == ["lds.l @r15+,pr", "rts"])


def _angle_sites(ops, slot):
    # Match an accumulator by a later read of the *same* angle as the high
    # byte input to the common polar-velocity helper. Skip any clamp/phase
    # transition as well; zero is a valid initial wrapping angle.
    for i, op in enumerate(ops):
        if not re.fullmatch(r"(add|sub) r\d+,r0", op):
            continue
        load = re.fullmatch(r"mov.w (@(?:r\d+|\(\d+,r\d+\))),r0", ops[i-1])
        if not load or ops[i+1] != f"mov.w r0,{load[1]}":
            continue
        addr = load[1]
        base = re.search(r"r\d+", addr)[0]
        if f"mov.l {slot},{base}" not in ops[max(0, i-7):i-1]:
            continue
        for j in range(i+2, min(i+95, len(ops)-6)):
            if ops[j:j+4] != [f"mov.l {slot},r5", f"mov.w {addr.replace(base, 'r5')},r0",
                              "extu.w r0,r0", "mov r0,r5"]:
                continue
            if ops[j+4] != "shlr8 r5" or not any(x.startswith("mov.l #0x8c0b5034,")
                                                 for x in ops[j+5:j+13]):
                continue
            if (ops[i+3] == ops[i-1] and ops[i+4] == "extu.w r0,r0"
                    and ops[i+6].startswith("cmp/ge ") and ops[i+7].startswith("bt ")):
                yield i, i+7
            elif op.startswith('add '):
                yield i, None
            break


def _guidance(ops, loads):
    # A controller brackets the same turn helper with two thresholds, then
    # calls it again unconditionally. Preserve all calls on the primary pass.
    helpers = []
    for i, (_, width, _, addr, reg) in loads.items():
        if width != 'w' or reg != 'r0' or ops[i+2] != f"mov.w r0,{addr}":
            continue
        if i+4 not in loads or loads[i+4][1:3] != loads[i][1:3]:
            continue
        if ops[i+1] == "add #1,r0" and ops[i+6].startswith('cmp/ge '):
            test = i+6
        elif ops[i+1] == "add #-1,r0" and ops[i+5] == "cmp/pz r0":
            test = i+5
        else:
            continue
        if ops[test+1].startswith("bt ") and ops[test+3].startswith("bsr "):
            helpers.append((ops[i+1], ops[test+3]))
    return (len(helpers) == 2 and helpers[0][0] != helpers[1][0]
            and helpers[0][1] == helpers[1][1] and ops.count(helpers[0][1]) == 3)


def _script_distances(ops):
    # Scope to the VM argument registers, integer -> Q16 conversion, immediate
    # position integration and same-axis clearing. Do not accept a persistent
    # velocity or repeated probe. The caller PR is also checked at runtime.
    for i, op in enumerate(ops):
        write = re.fullmatch(r"mov.l (r\d+),@\((8|12),(r\d+)\)", op)
        if not write or i < 4:
            continue
        value, offset, base = write.groups()
        arg = re.fullmatch(r"mov.l #0x8c3fc13[048c],(r\d+)", ops[i-3])
        if not arg or ops[i-2:i] != [f"mov.l @{arg[1]},{value}", f"shll16 {value}"]:
            continue
        for j in range(i+1, min(i+24, len(ops)-7)):
            if not ops[j].startswith("mov.l #0x8c06d1fe,"):
                continue
            zero = re.fullmatch(r"mov #0,(r\d+)", ops[j+5])
            if (zero and ops[j+1].startswith("jsr ") and ops[j+3] == "mov.w #136,r0"
                    and re.fullmatch(rf"mov.l {zero[1]},@\({offset},r\d+\)", ops[j+6])):
                yield i, base[1:], int(offset)//4-2, value[1:]


def _sound_timer_branch(ops, pcs, loads, calls):
    """Two-state map sound jobs. Hold the whole running state, never the first cue."""
    # The first branch initializes the job. The second runs its clocks, with
    # a common exit that can still check the camera when we hold a half step.
    if (ops[2:4] != ["mov.l r4,@(4,r15)", "mov.l @(4,r15),r2"]
            or loads.get(8, ())[1:3] != ("w", 6)
            or ops[9:11] != ["extu.w r0,r0", "cmp/eq #0,r0"]
            or ops[12] != "cmp/eq #1,r0" or not ops[11].startswith("bt ")
            or not ops[13].startswith("bt ") or not ops[14].startswith("bra ")):
        return None
    # Only play, stop, destroy and off-screen cleanup. A spawner, physics
    # callback or arbitrary script with a sound side effect must not match.
    if not {"8c0d9c2c", "8c05f278"} <= calls <= {
            "8c0d9c2c", "8c0d9ed4", "8c05f278", "8c11f40c"}:
        return None
    run = int(ops[13].split()[1], 16)
    exit_pc = int(ops[14].split()[1], 16)
    if not pcs[14] < int(ops[11].split()[1], 16) < run < exit_pc:
        return None
    for i, (start, width, offset, address, reg) in loads.items():
        if pcs[start] != run or width != "w" or offset not in (8, 10):
            continue
        if (ops[i+1:i+5] == [f"add #-1,{reg}", f"mov.w {reg},{address}",
                             f"exts.w {reg},{reg}", f"tst {reg},{reg}"]
                and ops[i+5].startswith("bf ")
                and pcs[i+5] < int(ops[i+5].split()[1], 16) < exit_pc):
            return 13
    return None


def apply(source, ns):
    edits = {}
    counts = Counter()
    functions = list(_FN.finditer(source))
    for n, fn in enumerate(functions):
        start = fn.end()
        end = functions[n+1].start() if n+1 < len(functions) else len(source)
        body = source[start:end]
        if "static_cast<std::uint32_t>(176);" not in body:
            continue
        instructions = list(_INS.finditer(body))
        if not instructions:
            continue
        ops = []
        for inst in instructions:
            op = inst[2]
            if op.startswith(("mov.w 0x", "mov.l 0x")):
                const = re.match(r"    c\.r\[\d+\] = (?:static_cast<std::uint32_t>\()?(\d+|0x[0-9a-f]+)u?\)?;", body[inst.end():inst.end()+100])
                if const:
                    op = op[:6] + "#" + const[1] + op[op.index(","):]
            ops.append(op)
        # Bounded look-ahead stops at the function boundary, including
        # truncated tails, without consuming the next function's prologue.
        ops.extend([""] * 12)
        slot = _workspace(ops)
        if not slot:
            continue
        pcs = [int(x[1], 16) for x in instructions]
        loads = _loads(ops, slot)

        if "fn_8c0d9c2c(c, m);" in body:
            callback = body.split("\n}", 1)[0]
            calls = set(re.findall(r"\bfn_(8c[0-9a-f]{6})\(c, m\);", callback))
            branch = _sound_timer_branch(ops, pcs, loads, calls)
            if branch is not None and "call_indirect(" not in callback:
                at = start + instructions[branch].start()
                edits[at] = (f"    if (c.t && {ns}hold_sound_timer(m.read32(c.r[15] + 4u))) "
                             "c.t = false;\n")
                counts["sound_clock"] += 1

        def gate(idx, branch=None, t_value=True):
            if idx is not None:
                at = start + instructions[idx].end()
                if at in edits or not source.startswith("    c.r[", at):
                    raise ValueError(f"unexpected task update at {pcs[idx]:#x}")
                edits[at] = f"    if (!{ns}skip_task_clock())\n    "
            if branch is not None:
                at = start + instructions[branch].start()
                if at in edits:
                    raise ValueError(f"duplicate task branch at {pcs[branch]:#x}")
                edits[at] = f"    if ({ns}skip_task_clock()) c.t = {str(t_value).lower()};\n"

        for i in motion.resistance_clocks(ops, pcs):
            gate(i)
            counts["resistance"] += 1
        if "fn_8c0d9c2c(c, m);" in body:
            cooldown = motion.contact_cooldown(ops, slot)
            if cooldown is not None:
                gate(cooldown)
                counts["contact_cooldown"] += 1

        if "fn_8c074000(c, m);" in body:
            i = motion.scripted_sweep(ops)
            if i is not None:
                at = start + body.index("        c.pc = ", instructions[i].end(),
                                        instructions[i+2].start())
                edits[at] = f"        {ns}mark_sweep_distance(c.r[4], {ns}SweepKind::ScriptX);\n"
                counts["script_step"] += 1
            for i in motion.walk_budgets(ops, slot):
                at = start + instructions[i+1].start()
                if not body.startswith("    c.r[3] = m.read32(c.r[1] + 8u);", instructions[i].end()):
                    raise ValueError(f"unexpected walk budget at {pcs[i]:#x}")
                edits[at] = f"    c.r[3] = {ns}walk_distance(c.r[1], c.r[3]);\n"
                counts["walk_budget"] += 1

        for i, reg, arg in motion.sprite_spins(ops, slot):
            at = start + instructions[i].end()
            if at in edits or not source.startswith(f"    c.r[1] += c.r[{reg}];", at):
                raise ValueError(f"unexpected sprite spin at {pcs[i]:#x}")
            edits[at] = (f"    if ({ns}combat_active()) c.r[{reg}] = "
                         f"{ns}spin_half_step(m.read32(c.r[15] + {arg}u), c.r[{reg}]);\n")
            counts["sprite_spin"] += 1

        field = motion.oscillation(ops, slot)
        if field is not None:
            # Split the Q16 displacement, keep the ramp and flag transitions together.
            for i in (19, 31):
                at = start + instructions[i+1].start()
                edits[at] = f"    if ({ns}combat_active()) c.r[1] = 14u;\n"
            for i in (45, 51, 63, 75, 81):
                at = start + instructions[i].end()
                edits[at] = (f"    if (!{ns}combat_active() || !{ns}hold_private_clock(m.read32(c.r[15]) + "
                             f"{field}u, {pcs[45]:#x}u))\n    ")
            counts["oscillation"] += 1

        for kind, update, branch, hold in _timer_sites(ops, pcs, loads, slot):
            if kind == "wait" and _collision_poll(ops, pcs, branch):
                entry = pcs.index(int(ops[branch].split()[1], 16))
                call = body[instructions[entry+2].end():instructions[entry+3].start()]
                if "nop (delay slot)" not in call or "fn_8c0b2450(c, m);" not in call:
                    raise ValueError("Unexpected collision poll call or delay slot")
                gate(update)
                at = start + instructions[branch].start()
                edits[at] = f"    c.t = {ns}collision_poll_ready(m, c.t);\n"
                counts["collision_poll"] += 1
            else:
                gate(update, branch, hold)
            counts[kind] += 1

        if _POLAR in body and any(m in body for m in _MOTION):
            for update, branch in _angle_sites(ops, slot):
                gate(update, branch)
                counts["phase"] += 1

        if not any(m in body for m in _MOTION) and _guidance(ops, loads):
            # Skip only direct, void-result calls. Never intercept a resume PC.
            needle = f"fn_{fn[1]}(c, m);"
            for call in re.finditer(r"c\.pc = 0x[0-9a-f]+u; (" + re.escape(needle) + ")", source):
                if re.match(r"\s+\}\s+L_\w+:;?\s+(?:// block [^\n]+\s+)?// [^:]+: mov.l @r15,r\d", source[call.end():call.end()+180]):
                    edits[call.start(1)] = f"if (!{ns}skip_task_clock()) "
                    counts["guidance"] += 1

        if body.count("fn_8c06d1fe(c, m);") == 1:
            for i, base, axis, value in _script_distances(ops):
                pos = start + instructions[i].end()
                at = source.index("\n", pos) + 1
                edits[at] = (f"    if (c.pr == 0x8c07932cu) "
                             f"{ns}mark_script_distance(c.r[{base}], {axis}u, c.r[{value}]);\n")
                counts["distance"] += 1

    # Like the target-clamp checks in P3-E, fail the build on translation
    # drift rather than silently changing which clocks or distances are live.
    expected = dict(wait=7, reload=7, lifetime=9, phase=2, guidance=1, distance=1,
                    collision_poll=1, sound_clock=2, resistance=3,
                    contact_cooldown=1, script_step=1, walk_budget=4, sprite_spin=5, oscillation=1)
    if counts != expected:
        raise ValueError(f"P3-F translation changed: expected {expected}, found {dict(counts)}")
    print("P3-F task clocks:", dict(counts))
    parts = []
    last = 0
    for pos, insert in sorted(edits.items()):
        parts.extend((source[last:pos], insert))
        last = pos
    parts.append(source[last:])
    return item_clocks("".join(parts), ns)


# The item dispatcher shares callbacks across the item table. Match the
# actual counter operation and its store; the same offsets in adjacent
# callbacks also hold quantities, bounce damping and animation data.
# Columns: PC low word, register, store, task stack offset or counter, clock.
_ITEM_DECREMENTS = (
    (0x892a, 2, "mov.b r2,@(r0,r3)", 8, "Pickup"),
    (0x89d0, 0, "mov.w r0,@(6,r15)", 8, "Life"),
    (0x8c8c, 3, "mov.b r3,@r1", "c.r[1]", "Chain"),
    (0x94e2, 2, "mov.w r2,@(r0,r3)", 8, "Transform"),
    (0xa3e0, 3, "mov.w r3,@(r0,r2)", 8, "State"),
    (0xba6c, 3, "mov.w r3,@(r0,r2)", 4, "State"),
    (0xbe4a, 3, "mov.w r3,@(r0,r2)", 4, "State"),
    (0xc450, 3, "mov.w r3,@(r0,r2)", 12, "State"),
    (0xc47a, 2, "mov.w r2,@(r0,r3)", 12, "Turn"),
    (0xc844, 3, "mov.w r3,@(r0,r2)", 8, "Contact"),
)

# Restart one timer, never the lifetime inherited by a replacement.
_ITEM_RELOADS = (
    (0x7fb8, "mov.b r2,@r3", "c.r[3]", "Chain"),
    (0x9498, "mov.w r3,@(r0,r2)", 12, "Transform"),
    (0xa36c, "mov.w r0,@r8", 4, "State"),
    (0xb962, "mov.w r0,@r8", 12, "State"),
    (0xc3fa, "mov.w r3,@(r0,r2)", 4, "State"),
    (0xc4aa, "mov.w r1,@(r0,r3)", 12, "Turn"),
    (0xc570, "mov.w r1,@(r0,r3)", 12, "Turn"),
    (0xc7ea, "mov.w r3,@(r0,r2)", 4, "Contact"),
)


# Gravity comes from a workspace field missed by the immediate-acceleration
# matcher. The other two sums drive a quantized angle tested by the script.
_ITEM_SUMS = (
    (0x7734, 2, "mov.l r1,@(12,r3)", 20, "Gravity"),
    (0x96a0, 3, "mov.w r1,@(r0,r2)", 16, "Spin"),
    (0x972c, 2, "mov.l r1,@(r0,r3)", 4, "Spin"),
)

# Gate the discrete ground response, angular damping and angle together.
# Weapon rotation has a separate phase and must not retrigger at zero.
# Each taken branch rejoins the original path, including pickup and culling.
_ITEM_BRANCHES = (
    (0x966a, 0x9692, 18, 16, "Spin"),
    (0xc070, 0xc0a6, 7, 8, "Spin"),
    (0xc0b0, 0xc0dc, 7, 8, "Spin"),
    (0xd866, 0xd8bc, 16, 8, "Rotation"),
)


def item_clocks(source, ns):
    def call(op, owner, clock):
        if isinstance(owner, int):
            owner = f"m.read32(c.r[15] + {owner}u)"
        return f"{ns}{op}_item_clock({owner}, {ns}ItemClock::{clock})"

    edits = {}
    for pc, reg, store, owner, clock in _ITEM_DECREMENTS:
        anchor = f"    // 0x8c0b{pc:04x}: add #-1,r{reg}\n"
        body = (f"    c.r[{reg}] += static_cast<std::uint32_t>((-1));\n"
                f"    // 0x8c0b{pc+2:04x}: {store}\n")
        # The pickup lock is shared by two translated entry points.
        edits[anchor] = (body, f"    if (!{call('hold', owner, clock)})\n    ",
                         2 if clock == "Pickup" else 1)
    for pc, store, owner, clock in _ITEM_RELOADS:
        anchor = f"    // 0x8c0b{pc:04x}: {store}\n"
        edits[anchor] = ("    m.write", f"    {call('reset', owner, clock)};\n", 1)

    for pc, reg, store, owner, clock in _ITEM_SUMS:
        anchor = f"    // 0x8c0b{pc:04x}: add r{reg},r1\n"
        body = f"    c.r[1] += c.r[{reg}];\n    // 0x8c0b{pc+2:04x}: {store}\n"
        edits[anchor] = (body, f"    if (!{call('hold', owner, clock)})\n    ", 1)
    for pc, target, cycles, owner, clock in _ITEM_BRANCHES:
        anchor = f"    // 0x8c0b{pc:04x}: bt 0x8c0b{target:04x}\n"
        body = (f"    c.cycles += {cycles};\n"
                f"    if (c.t) {{ c.cycles += 1; goto L_8c0b{target:04x}; }}")
        edits[anchor] = (body, f"    if (!c.t && {call('hold', owner, clock)}) c.t = true;\n", 1)
    # Scan the translation once. An unexpected duplicate or changed code
    # shape must fail generation instead of silently losing a clock.
    remaining = {key: count for key, (_, _, count) in edits.items()}

    def inject(match):
        key = match[0]
        expected, insertion, _ = edits[key]
        if not source.startswith(expected, match.end()):
            raise ValueError(f"P3-K unexpected translation at {key.strip()}")
        remaining[key] -= 1
        return key + insertion

    result = re.sub("|".join(map(re.escape, edits)), inject, source)
    changed = [key.strip() for key, count in remaining.items() if count]
    if changed:
        raise ValueError(f"P3-K item clock site count changed: {changed}")
    return result
