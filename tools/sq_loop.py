"""Recognize a counted SH-4 word copy with the emitter's exact 6+1 timing.

Run on LF-normalized dream-translate output before other post-passes.
The runtime checks the operand values and the event deadline. On rejection
the original loop, including every poll and resume target, executes as usual.
"""

from __future__ import annotations

import re


_INCLUDE = '#include "dream/runtime/sh4/sq_loop.h"\n'

# Extract candidate operands only. Validate the entire emitted block below,
# including the actual C++ statements, before inserting a shortcut.
_HEAD = re.compile(
    r"^L_([0-9a-f]{8}):\n"
    r"    // block 0x\1 fp mode pr=[01?] sz=[01?]\n"
    r"(?=    // 0x\1: mov\.l @r([0-9]{1,2})\+,r([0-9]{1,2})\n.*\n"
    r"    // 0x[0-9a-f]{8}: mov\.l r\3,@r([0-9]{1,2})\n.*\n"
    r"    // 0x[0-9a-f]{8}: add #4,r\4\n.*\n"
    r"    // 0x[0-9a-f]{8}: add #-1,r([0-9]{1,2})\n)",
    re.MULTILINE,
)


def _body(pc, src, dst, tmp, count):
    return f"""    // 0x{pc:08x}: mov.l @r{src}+,r{tmp}
    c.r[{tmp}] = m.read32(c.r[{src}]); c.r[{src}] += 4;
    // 0x{pc+2:08x}: mov.l r{tmp},@r{dst}
    m.write32(c.r[{dst}], c.r[{tmp}]);
    // 0x{pc+4:08x}: add #4,r{dst}
    c.r[{dst}] += static_cast<std::uint32_t>(4);
    // 0x{pc+6:08x}: add #-1,r{count}
    c.r[{count}] += static_cast<std::uint32_t>((-1));
    // 0x{pc+8:08x}: cmp/pl r{count}
    c.t = static_cast<std::int32_t>(c.r[{count}]) > 0;
    // 0x{pc+10:08x}: bt {pc:#x}
    c.cycles += 6;
    if (c.t) {{ c.cycles += 1; if (c.cycles >= c.next_event) {{ c.pc = 0x{pc:08x}u; deliver_irq(c, m); }} goto L_{pc:08x}; }}
L_{pc+12:08x}:
"""


def transform(text: str) -> tuple[str, int]:
    """Return the transformed translation unit and number of specialized loops."""
    sites = 0

    def insert(match):
        nonlocal sites
        pc = int(match[1], 16)
        src, tmp, dst, count = map(int, match.groups()[1:])
        registers = {src, tmp, dst, count}
        if pc & 1 or len(registers) != 4 or max(registers) > 15:
            return match[0]
        if not text.startswith(_body(pc, src, dst, tmp, count), match.end()):
            return match[0]
        sites += 1
        return (match[0] + f"    if (::dream::sh4::try_sq_loop<{src}, {dst}, {tmp}, {count}>(c, m)) "
                f"goto L_{pc+12:08x};\n")

    result = _HEAD.sub(insert, text)
    if sites and _INCLUDE not in result:
        result = _INCLUDE + result
    return result, sites
