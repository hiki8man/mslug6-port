"""P3-M: advance discrete table-driven event controllers at script rate."""
import re

from task_timing import _FN, _INS, _loads, _workspace


# Each row is three 16-bit words (opcode, time, active). One scan arms
# matching rows, a second dispatches active rows and writes back their state.
_ROW = ["mov.w @(2,r15),r0", "extu.w r0,r0", "mov r0,r3",
        "shll r0", "shll2 r3", "add r3,r0"]
_EPILOGUE = ["add #12,r15", "lds.l @r15+,pr", "mov.l @r15+,r8", "rts"]
_LITERAL = re.compile(r"    c\.r\[\d+\] = (?:static_cast<std::uint32_t>\()?(\d+|0x[0-9a-f]+)u?\)?;")


def _controller(ops, pcs, table):
    """Require both scans and a matching terminal increment of work.time."""
    if (len(ops) < 100 or ops[:3] != ["mov.l r8,@-r15", "sts.l pr,@-r15", "add #-12,r15"]
            or ops[-4:] != _EPILOGUE or ops.count("rts") != 1
            or _workspace(ops) != "@(4,r15)" or ops[7] != "mov.l r3,@(4,r15)"):
        return None

    # No computation or dispatch precedes the gate. Check the two scans
    # agree on all three column addresses and use the same end sentinel.
    if (any(ops[i:i+6] != _ROW for i in (16, 28, 41, 55, 67))
            or ops[15] != "bra " + pcs[41]
            or ops[23] != "mov.w @(r0,r1),r2" or ops[27] != "bf " + pcs[38]
            or ops[34] != "mov #1,r2" or ops[36:38] != ["add r0,r3", "mov.w r2,@r3"]
            or ops[51] != "bf " + pcs[16] or not re.fullmatch(r"cmp/eq #\d+,r0", ops[50])
            or ops[62:65] != ["mov.w @(r0,r1),r0", "extu.w r0,r0", "cmp/eq #1,r0"]
            or ops[74] != "mov.w @(r0,r2),r0" or "braf r0" not in ops[75:90]):
        return None
    base = table.get(47)
    if not base or any(table.get(i) != base + n for i, n in ((22, 2), (35, 4), (61, 4), (73, 0))):
        return None
    if not any(op == ops[50] and ops[i+2] == "bra " + pcs[55]
               for i, op in enumerate(ops[90:-8], 90)):
        return None

    # The equality check and the last read/modify/write must reference
    # exactly the same private word. Row indices are unrelated counters.
    loads = _loads(ops + [""] * 3, "@(4,r15)")
    match = loads.get(25)
    step = loads.get(len(ops)-7)
    if (not match or not step or match[1] != "w" or match[1:3] != step[1:3]
            or ops[26] != f"cmp/eq {match[4]},r2" or ops[-6] != f"add #1,{step[4]}"
            or ops[-5] != f"mov.w {step[4]},{step[3]}"):
        return None
    return match[2]


def apply(source, ns):
    edits = []
    for fn in _FN.finditer(source):
        end = source.find("\n}", fn.end())
        if end < 0 or source.find(": braf r0\n", fn.end(), end) < 0:
            continue
        ins = list(_INS.finditer(source, fn.end(), end+1))
        if len(ins) < 100 or ins[7][2] != "mov.l r3,@(4,r15)":
            continue
        ops = [i[2] for i in ins]
        table = {}
        for i in (5, 22, 35, 47, 61, 73):
            literal = _LITERAL.match(source, ins[i].end())
            if literal:
                table[i] = int(literal[1], 0)
        if table.get(5) != 176 or not ops[5].startswith("mov.w 0x"):
            continue
        ops[5] = "mov.w #176,r0"
        offset = _controller(ops, [i[1] for i in ins], table)
        if offset is None:
            continue

        # Holding just the final increment would repeatedly arm and
        # dispatch the same events. Branch once before scratch flags are
        # cleared, leaving resumed internal blocks and child tasks alone.
        field = "c.r[3]" + (f" + {offset}u" if offset else "")
        site = ins[-6][1]
        label = "event_wait_" + site[2:]
        # Initialization invokes the controller synchronously. Row zero
        # belongs to this call, before the first interval has elapsed.
        edits.append((ins[8].start(),
                      f"    if (m.read16({field}) && {ns}hold_private_clock({field}, {site}u)) goto {label};\n"))
        edits.append((ins[-4].start(), label + ":\n"))
    parts = []
    start = 0
    for pos, replacement in edits:
        parts.extend((source[start:pos], replacement))
        start = pos
    parts.append(source[start:])
    return "".join(parts)
