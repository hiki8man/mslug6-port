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
