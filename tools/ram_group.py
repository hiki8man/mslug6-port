"""Share one checked RAM span between ordinary SH-4 loads and stores.

Optional post-pass over dream-translate output. Keep the original statements
for MMIO, tracing, unaligned addresses and every other failed guard. No
instruction, hook, label, cycle charge or poll is moved outside its block.
"""

from __future__ import annotations

from functools import lru_cache
import re
from typing import NamedTuple


_REG = r"(?:1[0-5]|[0-9])"
_ADDRESS = rf"@(?:r({_REG})|\(([0-9]{{1,2}}),r({_REG})\))"
_LOAD = re.compile(rf"mov\.([bwl]) {_ADDRESS},r({_REG})")
_STORE = re.compile(rf"mov\.([bwl]) r({_REG}),{_ADDRESS}")
_WIDTH = {"b": 1, "w": 2, "l": 4}
_INSN = re.compile(r"    // 0x([0-9a-f]{8}): (.+)")

# Only cross simple register operations. Check both the opcode and emitted
# expression so an extra side effect in a patched body ends the group.
_INTEGER = re.compile(r"(?:add|sub|mov|and|or|xor|extu\.[bw]|shl[lr](?:2|8|16)?) [r#0-9,-]+")
_ASSIGN = re.compile(
    rf"    c\.r\[({_REG})\] (?:[+\-&|^]|<<|>>)?= "
    rf"(?:c\.r\[{_REG}\](?: & 0x(?:ff|ffff)u)?|[0-9]+u?|"
    r"static_cast<std::uint32_t>\((?:[0-9]+|\(-[0-9]+\))\));")
_SHIFT = re.compile(
    rf"    c\.t = c\.r\[({_REG})\] (?:>> 31|& 1u); c\.r\[\1\] (?:<<|>>)= 1;")


class _Move(NamedTuple):
    base: str
    offset: int
    width: int
    store: bool
    changes_base: bool
    fast: str


@lru_cache(maxsize=8192)
def _move(asm, line):
    if load := _LOAD.fullmatch(asm):
        size, direct, displacement, indexed, reg = load.groups()
    elif store := _STORE.fullmatch(asm):
        size, reg, direct, displacement, indexed = store.groups()
    else:
        return None
    width = _WIDTH[size]
    offset = int(displacement or 0)
    if offset % width or offset > 15 * width:
        return None
    base = direct or indexed
    bits = width * 8
    addr = f"c.r[{base}]" + (f" + {offset}u" if displacement else "")
    ptr = f"aw_ram + {offset}u" if offset else "aw_ram"
    if load:
        call = f"m.read{bits}({addr})"
        fast = f"m.group_read<std::uint{bits}_t>({ptr})"
        value = call
        if bits < 32:
            value = (f"static_cast<std::uint32_t>(static_cast<std::int32_t>("
                     f"static_cast<std::int{bits}_t>({call})))")
        original = f"    c.r[{reg}] = {value};"
    else:
        call = f"m.write{bits}({addr}, "
        fast = f"m.group_write<std::uint{bits}_t>({ptr}, "
        value = f"c.r[{reg}]"
        if bits < 32:
            value = f"static_cast<std::uint{bits}_t>({value})"
        original = f"    {call}{value});"
    if line != original:
        return None
    return _Move(base, offset, width, not load, bool(load and reg == base),
                 line.replace(call, fast))


def transform(text: str, minimum=2, reads_only=False, *, pure_only=False,
              enabled=True) -> tuple[str, int]:
    """Return the modified translation unit and number of guarded groups.

    With pure_only, require adjacent loads or adjacent stores. Otherwise
    allow a mixture and intervening integer work without reordering either.
    """
    if not enabled:
        return text, 0
    if minimum < 2:
        raise ValueError("RAM groups require at least two accesses")
    lines = text.split("\n")
    out = []
    i = groups = 0
    while i + 1 < len(lines):
        if not lines[i].startswith("    // 0x") or ": mov." not in lines[i]:
            out.append(lines[i])
            i += 1
            continue
        first = None
        writes = False
        end = i
        fast = []
        count = span = alignment = 0
        for j in range(i, len(lines) - 1, 2):
            insn = _INSN.fullmatch(lines[j])
            if not insn:
                break
            pc, asm = int(insn[1], 16), insn[2]
            if first and pc != start_pc + j - i:
                break
            line = lines[j + 1]
            move = _move(asm, line)
            if not move:
                if not first or pure_only or not _INTEGER.fullmatch(asm):
                    break
                dest = _ASSIGN.fullmatch(line) or _SHIFT.fullmatch(line)
                if not dest or dest[1] == first.base:
                    break
                fast.append(line)
                continue
            if reads_only and move.store:
                break
            if not first:
                first, start_pc = move, pc
            elif move.base != first.base or (pure_only and move.store != first.store):
                break
            count += 1
            span = max(span, move.offset + move.width)
            alignment = max(alignment, move.width)
            writes |= move.store
            fast.append(move.fast)
            end = j + 2
            if move.changes_base:
                break
        if count < minimum:
            out.append(lines[i])
            i += 1
            continue
        guard = f"m.ram_group<{span}, {alignment}, {str(writes).lower()}>(c.r[{first.base}])"
        out.append(f"    if (auto* const aw_ram = {guard}) {{")
        # Leave any register-only suffix outside the guard. The nested
        # fallback is not itself an eligible block on a second pass.
        out.extend("    " + line for line in fast[:(end - i) // 2])
        out.append("    } else {")
        out.extend("    " + line for line in lines[i:end])
        out.append("    }")
        i = end
        groups += 1
    out.extend(lines[i:])
    return "\n".join(out), groups
