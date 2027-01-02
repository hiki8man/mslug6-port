"""Derive discrete setup and contact-only transitions from the task graph."""
from action_timing import _HEADER, _CALL, _SET, _PLAY
from task_timing import _INS

_MOVE = "fn_8c073ad6"
_CONTACT = "fn_8c0b1a20"
_POSE = "fn_8c06d0d4"
_RELEASE = "fn_8c07e0b4"


def deferred_release(seq, target, calls):
    # Flight hands off to a separate state whose first operation is to
    # release a slot. A direct exit or a synchronous tail has no extra tick.
    return (_MOVE in seq and _CONTACT in seq and target not in seq
            and calls.get(target, [])[:1] == [_RELEASE])


def classify(calls, stores):
    flight = {fn for fn, seq in calls.items() if _MOVE in seq and _CONTACT in seq}
    # Ignore data pointers stored at offset 8 of other structures. A setup
    # that calls the successor itself already contains a live flight step.
    setup = set()
    for fn, targets in stores.items():
        cb = [t for t in targets if t in calls]
        seq = calls[fn]
        if (len(cb) == 1 and cb[0] in flight and cb[0] not in seq
                and _MOVE not in seq and _CONTACT not in seq):
            setup.add(fn)
    entry = {fn for fn, seq in calls.items() if seq and seq[-1] in setup
             and not stores[fn] and _MOVE not in seq and _CONTACT not in seq}
    # After an impulse, only the pose / animation / contact tail may be
    # repeated, never the impulse, sound or random choices that led to it.
    rearm = {}
    for fn, seq in calls.items():
        if len(seq) != 3 or seq[:2] != [_POSE, _PLAY] or _CONTACT not in calls.get(seq[-1], []):
            continue
        if len(stores[fn]) != 1:
            continue
        motion = stores[fn][0]
        prev = calls.get(motion, [])
        if (_MOVE in prev and prev[-1] == seq[-1] and
                any(calls.get(t, [])[-1:] == [fn] for t in stores[motion])):
            rearm[fn] = motion
    return setup | entry, rearm


def landing_sites(ins, stores):
    """Ground bit selects one of several actions, before a shared hit-test tail."""
    ops = [m[2] for m in ins]
    for i in range(5, len(ops)):
        if (ops[i-4:i] != ["mov #36,r1", "mov.b @(r0,r1),r0", "extu.b r0,r0", "tst #128,r0"]
                or not ops[i].startswith("bt 0x") or not ops[i-5].endswith(",r0")):
            continue
        after = next((m for m in ins[i+1:] if m[1] == ops[i][3:]), None)
        if after and len({s[2] for s in stores if ins[i].end() < s.start() < after.start()}) >= 2:
            yield ins[i]


def smoothing_sites(source, ins):
    """v += (target - v) >> 1 on task velocity, followed immediately by motion."""
    ops = [m[2] for m in ins]
    for i in range(11, len(ops)-2):
        if (ops[i-7:i+1] != ["add r2,r1", "mov.l @r1,r2", "mov.l @(4,r15),r1",
                             "sub r2,r1", "shar r1", "mov.l @(r0,r3),r2",
                             "add r1,r2", "mov.l r2,@(r0,r3)"]
                or not ops[i+2].startswith("bsr 0x")):
            continue
        if (ops[i-11].replace(",r3", ",r2") == ops[i-9] and ops[i-9].replace(",r2", ",r4") == ops[i+1]
                and all(source.startswith(f"    c.r[{r}] = static_cast<std::uint32_t>(160);", ins[j].end())
                        for j, r in ((i-10, 0), (i-8, 1)))):
            yield ins[i]


def apply(source, ns):
    headers = list(_HEADER.finditer(source))
    names = {h[2]: h[1] for h in headers}
    calls, stores, sites = {}, {}, {}
    for i, h in enumerate(headers):
        end = headers[i+1].start() if i+1 < len(headers) else len(source)
        calls[h[1]] = [m[2] for m in _CALL.finditer(source, h.end(), end)]
        sites[h[1]] = list(_SET.finditer(source, h.end(), end))
        stores[h[1]] = [names.get(m[2]) for m in sites[h[1]]]
    setup, rearm = classify(calls, stores)
    edits = []
    for i, h in enumerate(headers):
        seq = calls[h[1]]
        for site, target in zip(sites[h[1]], stores[h[1]]):
            if deferred_release(seq, target, calls):
                edits.append((site.end(), f"\n    if ({ns}combat_active()) "
                              f"{ns}note_release_handoff(c.r[{site[3]}], 0x{site[2]}u);"))
        if seq and _PLAY in seq and _CONTACT in calls.get(seq[-1], []):
            end = headers[i+1].start() if i+1 < len(headers) else len(source)
            ins = list(_INS.finditer(source, h.end(), end))
            for branch in landing_sites(ins, sites[h[1]]):
                edits.append((branch.end(), f"    if ({ns}combat_active()) "
                              f"c.t = !{ns}landing_event(m, 0x{h[2]}u, {branch[1]}u, !c.t);\n"))
            for write in smoothing_sites(source, ins):
                edits.append((write.end(), f"    if (!{ns}combat_active() || "
                              f"!{ns}hold_velocity_feedback(c.r[3]))\n    "))
        if h[1] in rearm:
            site, = sites[h[1]]
            edits.append((site.end(), f"\n    if ({ns}combat_active()) "
                          f"{ns}note_rearm(c.r[{site[3]}], 0x{site[2]}u, 0x{h[2]}u);"))
    for pos, insert in sorted(edits, reverse=True):
        source = source[:pos] + insert + source[pos:]
    release = ("    // 0x8c07e0ec: mov.b r3,@(r0,r2)\n"
               "    m.write8(c.r[2] + c.r[0], static_cast<std::uint8_t>(c.r[3]));")
    if source.count(release) != 1:
        raise RuntimeError("shared slot release not recognized")
    source = source.replace(release, release.replace("    m.write8(",
        f"    if (!{ns}combat_active() || !{ns}queue_slot_return(m, m.read32(c.r[15] + 4u), c.r[2]))\n"
        "        m.write8("))
    anchor = ("    // 0x8c088fe2: mov.l r0,@(16,r15)\n"
              "    m.write32(c.r[15] + 16u, c.r[0]);\n")
    if anchor not in source or not setup:
        raise RuntimeError("shared projectile setup not recognized")
    cases = "".join(f"        case 0x{h[2]}u:\n" for h in headers if h[1] in setup)
    return source.replace(anchor, anchor +
        f"    if ({ns}enabled()) {{\n"
        "        const auto entry = m.read32(c.r[15] + 8u);\n"
        "        switch (entry) {\n" + cases +
        f"            {ns}mark_projectile(m, c.r[0], entry, true); break;\n"
        f"        default: {ns}mark_projectile(m, c.r[0], entry, false); break;\n"
        "        }\n    }\n")
