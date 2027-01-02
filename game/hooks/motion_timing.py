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
