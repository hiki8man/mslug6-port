"""P3-M: identify entry waits on task work, including named callbacks."""
import re

from task_timing import _INS, _STACK, _workspace, _loads


_ENTRY = re.compile(r"^static void \w+__resume\([^\n]+\) \{$", re.M)
_WORD = re.compile(r"mov\.w (@r2|@\((\d+),r2\)),(r[03])")


def _wait(ops, pcs):
    # Require an unconditional wait at entry. A conditional decrement
    # following input, collision or a loop may be an ammo or hit counter.
    if len(ops) < 18 or ops[0] != "sts.l pr,@-r15":
        return None
    saved = re.fullmatch(r"mov\.l r4," + _STACK, ops[2])
    frame = re.fullmatch(r"add #-(\d+),r15", ops[1])
    slot = _workspace(ops)
    if not saved or not frame or not slot or ops[7] != f"mov.l {slot},r2":
        return None
    load = _WORD.fullmatch(ops[8])
    if not load:
        return None
    addr, offset, reg = load.groups()
    if ops[9:11] != [f"add #-1,{reg}", f"mov.w {reg},{addr}"]:
        return None
    # The compiler restores the old value before a post-decrement test.
    k = 12 if ops[11] == f"add #1,{reg}" else 11
    if ops[k] != f"exts.w {reg},{reg}":
        return None
    test = ops[k + 1]
    branch = k + 2
    jump = re.fullmatch(r"(bt|bf) (0x[0-9a-f]+)", ops[branch])
    if not jump or not ((jump[1] == "bt" and test == f"tst {reg},{reg}") or
                        (jump[1] == "bf" and test in (f"cmp/pz {reg}", f"cmp/pl {reg}"))):
        return None
    j = branch + 1
    if ops[j] == f"mov.l {saved[1]},r4" and ops[j+1].startswith("bsr "):
        j += 2  # publish the current state even on the waiting pass
    if ops[j:j+3] != [f"add #{frame[1]},r15", "lds.l @r15+,pr", "rts"]:
        return None
    if int(jump[2], 16) <= pcs[j+2] or any(pcs[i+1] != pcs[i]+2 for i in range(8, branch)):
        return None
    return int(offset or 0), branch, jump[1] == "bf"


def _publication(ops, saved, j):
    # Only accept assignment to the same task's next callback and a
    # converging publication call, with at most one intervening flag check.
    if (j+4 >= len(ops) or ops[j] != f"mov.l {saved},r2"
            or not re.fullmatch(r"mov.l 0x[0-9a-f]+,r3", ops[j+1])
            or ops[j+2] != "mov.l r3,@(8,r2)"):
        return False
    return any(ops[k] == f"mov.l {saved},r4" and ops[k+1].startswith("bsr ")
               for k in range(j+3, min(j+14, len(ops)-1)))


def _phase_waits(ops, pcs):
    # Re-read a countdown, branch past task->next if still positive,
    # then publish. When a parent forces the timer to one, keep polling
    # the parent and any secondary exit condition at the original rate.
    slot = _workspace(ops)
    saved = re.fullmatch("mov.l r4," + _STACK, ops[2])
    if not slot or not saved:
        return
    loads = _loads(ops + [""] * 4, slot)
    for i, (_, width, offset, addr, reg) in loads.items():
        if width != "w" or reg != "r0" or ops[i+1:i+3] != ["add #-1,r0", f"mov.w r0,{addr}"]:
            continue
        base = re.fullmatch(r"@\(\d+,r([23])\)", addr)
        forced = ops[i-4:i-1] == [f"mov.l {slot},r2", "mov #1,r0", f"mov.w r0,@({offset},r2)"]
        if not base or not (i == 8 or forced):
            continue
        for r in range(i+4, min(i+80, len(ops)-3)):
            if r not in loads or loads[r][1:3] != (width, offset) or ops[r+1] != "cmp/pl r0":
                continue
            b = r + 2
            if ops[b] == f"bra {pcs[b+1]}":
                b += 1
            if not ops[b].startswith("bt "):
                continue
            target = ops[b][3:]
            if target not in pcs or pcs.index(target) < b+4:
                continue
            j = pcs.index(target)-3
            if (forced or j == b+1) and _publication(ops, saved[1], j):
                yield i+1, base[1], offset
                break


def apply(source, ns):
    parts = []
    start = 0
    for fn in _ENTRY.finditer(source):
        end = source.find("\n}", fn.end())
        if end < 0 or source.find("static_cast<std::uint32_t>(176);", fn.end(), min(end, fn.end()+9000)) < 0:
            continue
        if source.find(": add #-1,r0", fn.end(), end) < 0 and source.find(": add #-1,r3", fn.end(), end) < 0:
            continue
        ins = list(_INS.finditer(source, fn.end(), end))
        if (len(ins) < 18 or not ins[4][2].startswith("mov.w 0x") or
                not source.startswith("    c.r[0] = static_cast<std::uint32_t>(176);", ins[4].end())):
            continue
        ops = [x[2] for x in ins]
        ops[4] = "mov.w #176,r0"
        site = _wait(ops, [int(x[1], 16) for x in ins])
        if not site:
            if source.find(": cmp/pl r0\n", fn.end(), end) < 0:
                continue
            for i, reg, offset in _phase_waits(ops, [x[1] for x in ins]):
                a, b = ins[i].end(), ins[i+2].start()
                if "\nL_" in source[a:b] or ns in source[a:b] or "c.cycles" in source[a:b]:
                    raise ValueError(f"overlapping phase wait at {ins[i][1]}")
                parts.extend((source[start:a],
                              f"    if (!{ns}hold_private_clock(c.r[{reg}] + {offset}u, {ins[i][1]}u)) {{\n",
                              source[a:b], "    }\n"))
                start = b
            continue
        offset, branch, waiting = site
        a, b = ins[9].start(), ins[branch].start()
        # Never span a resumption label or another patch. Keep the branch
        # itself and its cycle accounting on both halves of the wait.
        if "\nL_" in source[a:b] or ns in source[a:b]:
            raise ValueError(f"overlapping task wait at {ins[9][1]}")
        parts.extend((source[start:a],
                      f"    if ({ns}hold_private_clock(c.r[2] + {offset}u, {ins[9][1]}u)) {{\n"
                      f"        c.t = {str(waiting).lower()};\n"
                      "    } else {\n", source[a:b], "    }\n"))
        start = b
    parts.append(source[start:])
    return "".join(parts)
