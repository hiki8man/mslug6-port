"""P3-O: preserve RNG consumption at discrete decisions, never at the PRNG itself."""
import re
from collections import Counter

import motion_timing as motion
from action_timing import _CALL, _HEADER, _PLAY, _SET, _START, _TEST
from task_timing import _INS, _workspace

_DRAW = "fn_8c05bb30"
_SAMPLE = "fn_8c05bb8e"
_POSE = ("fn_8c06d0d4", "fn_8c061df8")
_MOTION = ("fn_8c06d1fe", "fn_8c061df8")
_CONTACT = "fn_8c0b2450"


def _poll(ops):
    # The complete predicate owns its saturating probability counter.
    # A failed poll returns false. Constant thresholds, masks, ranges and
    # draws that directly generate a direction or speed are not predicates.
    for i, op in enumerate(ops):
        if op != "extu.w r0,r0" or not i or not ops[i-1].startswith("jsr @"):
            continue
        if ops[i+1:i+5] == ["mov r0,r3", "mov.w @(2,r15),r0", "extu.w r0,r0", "cmp/ge r0,r3"]:
            j = i + 5
        elif (ops[i+1:i+2] == ["mov.l @r15,r3"] and i+7 < len(ops)
              and re.fullmatch(r"mov #\d+,r2", ops[i+2])
              and ops[i+3:i+7] == ["add r3,r2", "mov.b @r2,r2", "extu.b r2,r2", "cmp/ge r2,r0"]):
            j = i + 7
        else:
            continue
        return (j < len(ops) and ops[j].startswith("bt ") and ops[-4] == "mov #0,r0"
                and ops[-2:] == ["lds.l @r15+,pr", "rts"])
    return False


def _setup(calls, targets, anim):
    # One draw, optional initial velocity/animation, stationary transform,
    # VM, and a deferred transition. Exclude live integration and hit tests.
    return (len(targets) == 1 and len(calls) >= 5
            and calls[:-4] in ((_DRAW,), (_SAMPLE, "fn_8c0b5034", _START))
            and calls[-4:-2] == _POSE and calls[-2] in anim
            and "fn_" + targets[0] not in calls and calls[-1] != _CONTACT)


def _duration(ops, pcs):
    # The same unsigned work word is decremented and reloaded after
    # movement. A positive count bypasses the next-state assignment.
    slot = _workspace(ops)
    if not slot:
        return
    for i in range(1, len(ops)-8):
        field = re.fullmatch(r"mov.w @\((\d+),r([23])\),r0", ops[i])
        # Conditional exits can already have a physics-specific lifetime.
        if not field or any(op.startswith(("bt ", "bf ", "bra ")) for op in ops[:i]):
            continue
        off, reg = field.groups()
        if (ops[i-1] != f"mov.l {slot},r{reg}"
                or ops[i+1:i+7] != ["add #-1,r0", f"mov.w r0,@({off},r{reg})",
                                    f"mov.l {slot},r3", f"mov.w @({off},r3),r0",
                                    "extu.w r0,r0", "cmp/pl r0"]
                or not ops[i+7].startswith("bt ")):
            continue
        target = ops[i+7][3:]
        if target in pcs and any(re.fullmatch(r"mov.l r\d+,@\(8,r\d+\)", op)
                                 for op in ops[i+8:pcs.index(target)]):
            yield i+1, reg, off


def _ordered_states(seq, targets, setups, edges, anim, contact):
    """Separate pure idle decisions, idle+contact and setup->motion handoffs."""
    roles = {}
    for pc, target in edges.items():
        calls = seq[pc]
        if (len(calls) != 6 or calls[:2] != _POSE or calls[2] not in anim
                or targets[pc] != [target] or target not in setups):
            continue
        # Either poll after the VM finishes, or test live contact on both passes.
        if calls[4] in contact and seq.get(calls[3][3:]) == (_DRAW,):
            roles[pc] = ("Contact", pc)
        elif seq.get(calls[4][3:]) == (_DRAW,) and calls[3] not in contact:
            roles[pc] = ("Idle", pc)
    for pc in edges:
        to = targets[pc]
        if len(to) == 1 and to[0] in roles and seq[pc] == (_START, "fn_" + to[0]):
            roles[pc] = roles[to[0]]
    for pc in setups:
        to, = targets[pc]
        if seq.get(to, ())[:2] == _MOTION and seq[to][-1] == seq[pc][-1]:
            roles[pc] = ("Launch", to)
    return roles


def _alternating(seq, targets, anim):
    """An inline random duration followed by motion, alternating with its peer."""
    pairs = {}
    for pc, calls in seq.items():
        if len(targets[pc]) != 1 or calls != (_DRAW, _START, "fn_" + targets[pc][0]):
            continue
        move, = targets[pc]
        update = seq.get(move, ())
        exits = targets.get(move, [])
        if (len(update) == 4 and update[:2] == _MOTION and update[2] in anim
                and len(exits) == 2 and exits[0] == exits[1] != pc):
            pairs[pc] = (move, exits[0])
    return [move for pc, (move, peer) in pairs.items() if peer in pairs and pairs[peer][1] == pc]


def _animation_sample(ops, i):
    """Match a masked speed refresh through task->animation (+5C) +12."""
    if i < 6 or i + 3 >= len(ops):
        return None
    arg = re.fullmatch(r"mov\.l @\((\d+),r15\),(r\d+)", ops[i-6])
    if not arg or ops[i-5] != "mov #92,r0":
        return None
    ptr = re.fullmatch(r"mov\.l @\(r0," + arg[2] + r"\),(r\d+)", ops[i-4])
    if not ptr:
        return None
    dst = re.fullmatch(r"mov " + ptr[1] + r",r(8|9|1[0-4])", ops[i-3])
    if (not dst or ops[i-2] != f"add #18,r{dst[1]}" or not ops[i].startswith("jsr @")
            or not re.fullmatch(r"and #\d+,r0", ops[i+1])
            or not re.fullmatch(r"add #\d+,r0", ops[i+2])
            or ops[i+3] != f"mov.w r0,@r{dst[1]}"):
        return None
    return arg[1], dst[1]


def _refresh_site(calls, anim):
    # An initializer can write the same field, then start another callback.
    # Only a single draw followed directly by the animation update is eligible.
    return (len(calls) >= 2 and calls.count(_DRAW) == 1
            and calls[-2] == _DRAW and calls[-1] in anim)


def apply(source, ns):
    headers = list(_HEADER.finditer(source))
    bodies = {m[2]: (m.end(), source[m.end():end.start()]) for m, end in zip(headers, headers[1:])}
    seq = {pc: tuple(m[2] for m in _CALL.finditer(body)) for pc, (_, body) in bodies.items()}
    anim = {_PLAY} | {"fn_" + pc for pc, calls in seq.items() if calls == (_PLAY,)}
    contact = {_CONTACT} | {"fn_" + pc for pc, calls in seq.items() if calls == (_CONTACT,)}
    targets = {pc: [m[2] for m in _SET.finditer(body)] for pc, (_, body) in bodies.items()}
    setups = {pc for pc, calls in seq.items() if _setup(calls, targets[pc], anim)}
    edits = []
    edges = {}
    counts = Counter()
    for pc, (start, body) in bodies.items():
        calls = seq[pc]
        # Named tasks and anonymous callbacks share this dispatch path.
        if calls and calls[0] == "fn_8c073ad6" and motion.fixed_probe(
                calls, [i[2] for i in _INS.finditer(body)]):
            sweep = _CALL.search(body)
            edits.append((start + sweep.start(), f"        {ns}mark_sweep_distance("
                          f"c.r[4], {ns}SweepKind::Probe);\n"))
            counts["fixed_probe"] += 1
        if _refresh_site(calls, anim):
            draw = next(m for m in _CALL.finditer(body) if m[2] == _DRAW)
            ins = list(_INS.finditer(body))
            i = next((j for j, op in enumerate(ins) if op[1] == draw[1]), -1)
            sample = _animation_sample([op[2] for op in ins], i)
            if sample:
                offset, reg = sample
                args = f"c, m.read32(c.r[15] + {offset}u), c.r[{reg}], {draw[1]}u"
                # Keep the SH-4 return label intact. A resumed call must also
                # record its result before the original mask/add/store.
                if not body[draw.end():ins[i+1].start()].endswith(f"L_{ins[i+1][1][2:]}:;\n"):
                    raise ValueError(f"missing animation draw return at {draw[1]}")
                edits.append((start + draw.start(2), f"if (!{ns}reuse_animation_sample({args})) "))
                edits.append((start + ins[i+1].start(), f"    {ns}remember_animation_sample({args});\n"))
                counts["animation_sample"] += 1
        if calls in ((_DRAW,), ("fn_8c07e348", _DRAW), (_DRAW, "fn_8c07e348")):
            ins = list(_INS.finditer(body))
            if _poll([i[2] for i in ins]):
                entry = f"void fn_{pc}(Ctx& c, Memory& m) {{ "
                if body.count(entry) != 1:
                    raise ValueError(f"missing probability wrapper {pc}")
                at = start + body.index(entry) + len(entry)
                edits.append((at, f"if ({ns}skip_probability_poll()) {{ c.r[0] = 0u; return; }} "))
                counts["poll"] += 1
        if len(calls) == 4 and calls[:2] == _MOTION and calls[2] in anim and targets[pc]:
            ins = list(_INS.finditer(body))
            ops = [x[2] for x in ins]
            if len(ops) < 18 or not body.startswith("    c.r[0] = static_cast<std::uint32_t>(176);", ins[4].end()):
                continue
            ops[4] = "mov.w #176,r0"
            for i, reg, off in _duration(ops, [x[1] for x in ins]):
                a, b = ins[i].end(), ins[i+2].start()
                if "\nL_" in body[a:b] or ns in body[a:b] or "c.cycles" in body[a:b]:
                    raise ValueError(f"overlapping duration {ins[i][1]}")
                edits.append((start+a, f"    if (!{ns}hold_random_duration(c.r[{reg}] + {off}u, {ins[i][1]}u)) {{\n"))
                edits.append((start+b, "    }\n"))
                counts["duration"] += 1
        for store in _SET.finditer(body):
            target = store[2]
            if (target not in setups or "fn_" + target in calls or len(calls) < 4
                    or calls[-1] != seq[target][-1] or seq[target][-2] not in calls):
                continue
            edges[pc] = target
            counts["setup_edge"] += 1
            # A hit must be sampled on both passes, including a short hit
            # that disappears before the next animation decision.
            prev = list(_CALL.finditer(body, 0, store.start()))[-1]
            if prev[2] in contact and _TEST.match(body, prev.end()):
                test = body.index("    c.t = (c.r[0] & c.r[0]) == 0;\n", prev.end(), store.start())
                at = start + body.index("\n", test) + 1
                edits.append((at, f"    c.t = !{ns}commit_setup_contact({prev[1]}u, !c.t);\n"))
                counts["contact"] += 1
    # Animation entry callbacks can store and immediately invoke an update.
    # A collision during that direct call has the same priority as when the
    # update itself is dispatched. Do not change the call or defer its work.
    direct = {pc: edges[t[0]] for pc, t in targets.items()
              if len(t) == 1 and t[0] in edges and pc not in edges
              and seq[pc][-2:] == (_START, "fn_" + t[0])}
    edges.update(direct)
    roles = _ordered_states(seq, targets, setups, edges, anim, contact)
    moves = _alternating(seq, targets, anim)
    if (Counter(kind for kind, _ in roles.values()) != dict(Idle=4, Contact=3, Launch=1)
            or len(moves) != 2):
        raise ValueError(f"unexpected ordered decisions {roles} {moves}")
    for move in moves:
        start, body = bodies[move]
        for site in _SET.finditer(body):
            # Run the movement and timer. Only committing a change of state
            # would let the next inline initializer draw half a tick too early.
            pos = body.index("    m.write32", site.start(), site.end())
            edits.append((start + pos, f"    if (!{ns}hold_ordered_transition())\n    "))
    for pc, (role, update) in roles.items():
        if role == "Contact" and update == pc:
            start, body = bodies[pc]
            vm = list(_CALL.finditer(body))[2]
            if not _TEST.match(body, vm.end()):
                raise ValueError(f"missing VM predicate in {pc}")
            edits.append((start + vm.start(2), f"if ({ns}repeat_contact_only()) c.r[0] = 0u; else "))
    before = (f"    if ({ns}enabled()) {{\n"
              f"        {ns}Decision decision{{}};\n"
              "        switch (c.r[1]) {\n"
              + "".join(f"        case 0x{pc}u: decision = {{{ns}Decision::{role}, 0x{target}u}}; break;\n"
                        for pc, (role, target) in sorted(roles.items()))
              + "        }\n"
              f"        if ({ns}begin_actor_step(c, m, decision)) goto L_8c05f3d0;\n"
              "    }\n")
    dispatch = [f"        case 0x{pc}u: {ns}capture_setup_pose(c.r[4], 0x{target}u); break;\n"
                for pc, target in sorted(edges.items())]
    print("P3-O task decisions:", dict(counts), "direct", len(direct), flush=True)
    if (len(setups) != 3 or len(direct) != 7
            or counts != dict(poll=3, setup_edge=8, contact=2, duration=1, animation_sample=1, fixed_probe=1)):
        raise ValueError(f"unexpected random decision sites {counts}, setups={len(setups)}")
    parts = []
    last = 0
    for pos, insert in sorted(edits):
        parts.extend((source[last:pos], insert))
        last = pos
    parts.append(source[last:])
    return "".join(parts), (before + f"    if ({ns}combat_active()) switch (c.r[1]) {{\n"
                            + "".join(dispatch) + "    }\n")
