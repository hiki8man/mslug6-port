"""Recognize time-dependent motion separately from instantaneous contact geometry."""
import re


def fixed_probe(calls, ops):
    # A temporary sweep queries terrain, publishes the contact, then destroys
    # itself in the same visit. Its velocity fields are the reach of the probe.
    return (calls == ("fn_8c073ad6", "fn_8c0b1a20", "fn_8c05f278")
            and ops.count("rts") == 1
            and ops.count("tst #32,r0") == 1
            and ops.count("mov.l @(20,r3),r0") == 1
            and not any(op.startswith(("bra ", "jmp ", "braf ")) for op in ops))


def resistance_clocks(ops, pcs):
    # With contact resistance, a task byte selects between two constant
    # speeds on the same axis. Tick that byte, not direction polling.
    for i in range(1, len(pcs) - 20):
        if ops[i+7] != "add #-1,r2" or not ops[i].startswith("mov.w #"):
            continue
        saved = re.fullmatch(r"mov\.l (@\(\d+,r15\)),r2", ops[i-1])
        store = re.fullmatch(r"mov\.l r1,@\((8|12),r2\)", ops[i+13])
        if not saved or not store or "mov.l r4," + saved[1] not in ops[:10]:
            continue
        arg = saved[1]
        if (ops[i+1:i+12] == [
                "mov.b @(r0,r2),r3", "tst r3,r3", f"bt {pcs[i+15]:#x}", f"mov.l {arg},r3",
                ops[i], "mov.b @(r0,r3),r2", "add #-1,r2", "mov.b r2,@(r0,r3)",
                f"mov.l {arg},r3", "mov.w #136,r0", "mov.l @(r0,r3),r2"]
                and ops[i+14:i+18] == [f"bra {pcs[i+20]:#x}",
                                       f"mov.l {arg},r2", "mov.w #136,r0", "mov.l @(r0,r2),r3"]
                and ops[i+19] == f"mov.l r1,@({store[1]},r3)"
                and all(ops[i+j].startswith("mov.l #") for j in (12, 18))):
            yield i+7


def scripted_sweep(ops):
    # The VM supplies a Q16 displacement and applies facing. Zeroing the
    # same field after a single sweep proves it isn't a persistent speed.
    for i, op in enumerate(ops):
        if op != "shll16 r1" or i < 3 or i+32 >= len(ops):
            continue
        arg = re.fullmatch(r"mov\.l (@\(\d+,r15\)),r3", ops[i-3])
        if not arg or f"mov.l r4,{arg[1]}" not in ops[:6]:
            continue
        arg = arg[1]
        if (ops[i-2:i+3] == ["mov.l #0x8c3fc130,r2", "mov.l @r2,r1", op,
                              "mov.w #160,r0", "mov.l r1,@(r0,r3)"]
                and ops[i+3:i+8] == [f"mov.l {arg},r0", "mov #36,r1", "mov.b @(r0,r1),r0",
                                     "extu.b r0,r0", "tst #1,r0"]
                and ops[i+9:i+17] == [f"mov.l {arg},r3", f"mov.l {arg},r0", "mov.w #160,r2",
                                      "mov.l @(r0,r2),r0", "neg r0,r0", "mov.w #160,r1",
                                      "add r3,r1", "mov.l r0,@r1"]
                and ops[i+26:i+33] == [f"mov.l {arg},r4", "mov.l #0x8c074000,r3", "jsr @r3",
                                       f"mov.l {arg},r2", "mov #0,r3",
                                       "mov.w #160,r0", "mov.l r3,@(r0,r2)"]):
            return i+28
    return None


def contact_cooldown(ops, slot):
    # The same contact path triggers a sound, tests a word cooldown and
    # decrements it before updating the independent invulnerability byte.
    for i in range(8, len(ops)-4):
        if (ops[i] == "add #-1,r3" and ops[i-8:i-4] == [
                f"mov.l {slot},r3", "mov #52,r0", "mov.w @(r0,r3),r2", "tst r2,r2"]
                and ops[i-4].startswith("bt ") and ops[i-3:i+5] == [
                    f"mov.l {slot},r2", "mov #52,r0", "mov.w @(r0,r2),r3", "add #-1,r3",
                    "mov.w r3,@(r0,r2)", f"mov.l {slot},r2", "mov #46,r0", "mov.b @(r0,r2),r3"]):
            return i
    return None


def oscillation(ops, slot):
    # A triangular speed ramp adds/subtracts a vertical offset and reverses
    # sign at zero. The ramp and its flags must advance on the same visit.
    if len(ops) < 83 or slot != "@r15" or ops[11] != "tst #2,r0":
        return None
    counter = re.fullmatch(r"mov #(\d+),r0", ops[17])
    if not counter:
        return None
    field = int(counter[1])
    bits = field + 2
    for i, sign in ((13, "add"), (25, "sub")):
        if ops[i:i+11] != [
                "mov.l @(4,r15),r2", "mov.w #136,r0", "mov.l @(r0,r2),r3", "mov.l @r15,r2",
                f"mov #{field},r0", "mov.w @(r0,r2),r2", "mov #15,r1", "shad r1,r2",
                "mov.l @(4,r3),r0", f"{sign} r2,r0", "mov.l r0,@(4,r3)"]:
            return None
    if (ops[7:11] == ops[36:40] and ops[8] == f"mov #{bits},r1" and ops[40] == "tst #1,r0"
            and ops[42:47] == ["mov.l @r15,r2", f"mov #{field},r0", "mov.w @(r0,r2),r3",
                               "add #-1,r3", "mov.w r3,@(r0,r2)"]
            and ops[48:53] == ["mov.l @r15,r0", f"mov #{field},r3", "mov.w @(r0,r3),r2",
                               "add #1,r2", "mov.w r2,@(r0,r3)"]
            and ops[54] == f"mov #{field},r0" and ops[63] == "or r1,r3"
            and ops[66:70] == ["mov.l @r15,r2", f"mov #{field},r0", "mov.w @(r0,r2),r1", "cmp/pl r1"]
            and ops[75:83] == ["and r1,r3", "mov.b r3,@(r0,r2)", "mov.l @r15,r3",
                               f"mov #{bits},r0", "mov #2,r2", "mov.b @(r0,r3),r1",
                               "xor r2,r1", "mov.b r1,@(r0,r3)"]):
        return field
    return None


def sprite_spins(ops, slot):
    # signed work word -> wrapping angle -> high byte of the sprite rotation.
    # A leaf routine may compute this for both graphics and child hitboxes.
    for i, op in enumerate(ops):
        if op not in ("add r3,r1", "add r2,r1") or i < 7 or i+11 >= len(ops):
            continue
        src, dst = (3, 2) if op == "add r3,r1" else (2, 3)
        arg = re.fullmatch(rf"mov\.l @\((\d+),r15\),r{dst}", ops[i+2])
        angle = re.fullmatch(r"mov #(\d+),r0", ops[i-6])
        rate = re.fullmatch(r"mov #(\d+),r1", ops[i-4])
        if not (arg and angle and rate and int(rate[1])+2 == int(angle[1])):
            continue
        if f"mov.l r4,@({arg[1]},r15)" not in ops[:12]:
            continue
        if (ops[i-7:i] == [
                f"mov.l {slot},r{dst}", angle[0], f"mov.l {slot},r{src}", rate[0],
                f"add r{src},r1", f"mov.w @r1,r{src}", f"mov.w @(r0,r{dst}),r1"]
                and ops[i+1:i+12] == [
                    f"mov.w r1,@(r0,r{dst})", arg[0], "mov #92,r0", f"mov.l @(r0,r{dst}),r{src}",
                    f"mov.l {slot},r1", angle[0], f"mov.w @(r0,r1),r{dst}", "mov #-8,r1",
                    f"shad r1,r{dst}", "mov #21,r0", f"mov.b r{dst},@(r0,r{src})"]):
            yield i, src, int(arg[1])


def walk_budgets(ops, slot):
    # The controller deducts vx from a signed Q16 distance and chooses
    # the stop comparison by facing. Never rescale the stored velocity.
    for i, op in enumerate(ops):
        if op != "sub r3,r1" or i < 6:
            continue
        arg = re.fullmatch(r"mov\.l (@\(\d+,r15\)),r3", ops[i-5])
        field = re.fullmatch(r"mov\.l @\((\d+),r2\),r1", ops[i-1])
        if not (arg and field and f"mov.l r4,{arg[1]}" in ops[:12]):
            continue
        if ops[i-6:i-1] != [f"mov.l {slot},r2", arg[0], "mov.w #136,r0",
                             "mov.l @(r0,r3),r1", "mov.l @(8,r1),r3"]:
            continue
        distance = field[1]
        if ops[i+1:i+5] != [f"mov.l r1,@({distance},r2)", f"mov.l {arg[1]},r0",
                            "mov #36,r1", "mov.b @(r0,r1),r0"]:
            continue
        if "tst #1,r0" not in ops[i+5:i+9]:
            continue
        tests = set()
        for j in range(i+7, min(i+30, len(ops)-1)):
            branch = re.fullmatch(r"cmp/(pz|pl) (r\d+)", ops[j])
            if not branch or not ops[j+1].startswith("b"):
                continue
            if any(ops[j-2:j] == [f"mov.l {slot},r{b}", f"mov.l @({distance},r{b}),{branch[2]}"]
                   for b in range(4)):
                tests.add(branch[1])
        if tests == {"pz", "pl"}:
            yield i - 2


def shared_wait(ops, pcs, loads, i):
    # Saturating word countdown, then at least two separate actions test
    # the same field before dispatch. Zero remains observable between ticks.
    start, width, offset, _, _ = loads[i]
    if width != "w" or start < 3 or start >= 16 or i+3 >= len(pcs):
        return False
    first = loads.get(start-3)
    if not first or first[1:3] != (width, offset):
        return False
    if ops[start-2:start] != [f"tst {first[4]},{first[4]}", f"bt {pcs[i+3]:#x}"]:
        return False
    checks = 0
    for j, (_, w, off, _, r) in loads.items():
        if i+3 < j < min(i+80, len(pcs)-2) and (w, off) == (width, offset):
            if ops[j+1] == f"tst {r},{r}" and ops[j+2].startswith("bf "):
                checks += 1
    return checks >= 2
