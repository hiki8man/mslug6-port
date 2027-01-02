"""Recognize a constant acceleration spilled while checking facing bits."""
import re

from task_timing import _FN, _INS, _MOTION, _STACK


_VALUE = re.compile(r"    c\.r\[(\d+)\] = (?:static_cast<std::uint32_t>\(\(?(-?\d+)\)?\)|(0x[0-9a-f]+)u);")


def _sites(ops, pcs, literals):
    for i, op in enumerate(ops):
        if not op.startswith("tst #") or i < 6 or i + 11 >= len(ops):
            continue
        mask = {"tst #1,r0": 8, "tst #2,r0": 12}.get(op)
        if not mask or ops[i-3:i] != ["mov #36,r1", "mov.b @(r0,r1),r0", "extu.b r0,r0"]:
            continue
        const = literals.get(i-6)
        slot = re.fullmatch(r"mov\.l r(\d+)," + _STACK, ops[i-5])
        task = re.fullmatch(r"mov\.l " + _STACK + ",r0", ops[i-4])
        if (not const or not slot or const[0] != slot[1] or not 0 < abs(const[1]) <= 0x20000
                or not task or slot[2] == task[1]):
            continue
        j = i + 2
        if ops[j] == "bra " + pcs[j+1]:
            j += 1
        neg = re.fullmatch(r"mov\.l " + re.escape(slot[2]) + r",(r\d+)", ops[j])
        if not neg or ops[j+1:j+3] != [f"neg {neg[1]},{neg[1]}", f"mov.l {neg[1]},{slot[2]}"]:
            continue
        j += 3
        # Some branches negate a separate sprite angle in parallel. Never
        # change that word or allow it to overlap the acceleration slot.
        angle = re.fullmatch(r"mov\.w @\((\d+),r15\),r0", ops[j])
        if angle:
            start = 0 if slot[2] == "@r15" else int(slot[2][2:].split(",")[0])
            if (start <= int(angle[1]) < start + 4 or ops[j+1:j+3] !=
                    ["neg r0,r0", f"mov.w r0,@({angle[1]},r15)"]):
                continue
            j += 3
        if (j + 6 >= len(ops) or ops[i+1] != "bt " + pcs[j]
                or literals.get(j+1) != ("0", 136)):
            continue
        arg = re.fullmatch(r"mov\.l " + re.escape(task[1]) + r",(r\d+)", ops[j])
        if not arg:
            continue
        pos = re.fullmatch(r"mov\.l @\(r0," + arg[1] + r"\),r(\d+)", ops[j+2])
        delta = re.fullmatch(r"mov\.l " + re.escape(slot[2]) + r",r(\d+)", ops[j+3])
        if not pos or not delta:
            continue
        value = re.fullmatch(rf"mov\.l @\({mask},r{pos[1]}\),r(\d+)", ops[j+4])
        if not value or len({value[1], pos[1], delta[1], "15"}) != 4:
            continue
        if ops[j+5:j+7] == [f"add r{delta[1]},r{value[1]}", f"mov.l r{value[1]},@({mask},r{pos[1]})"]:
            yield j+6, mask, pos[1], value[1]


def apply(source, ns):
    output = []
    previous = 0
    for fn in _FN.finditer(source):
        end = source.find("\n}", fn.end())
        if (end < 0 or source.find(": neg r", fn.end(), end) < 0
                or not any(source.find(call, fn.end(), end) >= 0 for call in _MOTION)):
            continue
        ins = list(_INS.finditer(source, fn.end(), end+1))
        ops = [inst[2] for inst in ins]
        pcs = [inst[1] for inst in ins]
        literals = {}
        for i, inst in enumerate(ins):
            if not ops[i].startswith(("mov.w 0x", "mov.l 0x", "mov #")):
                continue
            match = _VALUE.match(source, inst.end())
            if match:
                val = int(match[2] or match[3], 0)
                literals[i] = (match[1], val if val < 2**31 else val - 2**32)
        for k, offset, pos, val in _sites(ops, pcs, literals):
            at = ins[k].end()
            addr = f"c.r[{pos}] + {offset}u"
            write = f"    m.write32({addr}, c.r[{val}]);\n"
            if not source.startswith(write, at) or not any(source.find(call, at, end) >= 0 for call in _MOTION):
                continue
            output.extend((source[previous:at],
                           f"    if (!{ns}combat_active() || "
                           f"{ns}phys_inline_accel_allow(m, {pcs[k]}u, 9u, {offset}u, c.r[{pos}], c.r[{val}]))\n"
                           f"    {write}    else\n        c.r[{val}] = m.read32({addr});\n"))
            previous = at + len(write)
    output.append(source[previous:])
    return "".join(output)
