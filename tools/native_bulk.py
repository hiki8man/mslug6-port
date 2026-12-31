"""Optional normal-entry bindings for reviewed SHC and system SDK leaves.

Use native_sdk.fingerprint on a reviewed, unmodified translation. Store that
digest in the adapter. Do not generate a fresh digest inside the build hook.
"""

from dataclasses import dataclass
import re

if __package__:
    from . import native_sdk as sdk
else:
    import native_sdk as sdk


@dataclass(frozen=True)
class Binding:
    entry: int
    op: str
    digest: str
    table: int = 0
    fp0: bool = False


# Exact issue-timing paths including taken branch costs in emitted order.
_PATHS = {
    "Copy1": (4, 3),
    "Copy2": (4, 3),
    "Copy4": (4, 3),
    "Copy32": (1, 13, 1, 3),
    "Set1": (2, 1, 3),
    "Set2": (2, 1, 3),
    "Set4": (2, 1, 3),
    "Set8": (3, 2, 1, 3),
    "Set32": (4, 1, 8, 3),
    "SlowMvn": (4, 1, 1) + (4, 1) * 4 + (5,),
    "QuickMvn": (3, 1, 7) + (3,) * 17 + (2, 3, 1, 4, 1, 2, 4),
    "QuickEven": (8,) + (2,) * 15 + (1, 3),
    "QuickOdd": (8,) + (2,) * 15 + (1, 3),
    "Memcpy": (3, 1, 3, 1, 5, 1, 3, 1, 3, 1, 1, 4, 2, 1, 4, 2, 1, 4, 2,
               4, 3, 1, 2, 4, 2, 2, 4, 2, 1, 4, 5),
    "Memset": (3, 1, 3, 1, 3),
    "Strlen": (2, 1, 4, 1, 3),
    "Strncmp": (2, 1, 3, 3, 1, 5, 1, 5, 1, 3, 1, 9),
    "Strncpy": (3, 3, 2, 1, 4, 1, 2, 1, 3, 1, 3),
    "DiffCount": (4,),
    "MicroToCount": (16,),
}

# The byte, half-word and word loops have identical timings. So do the
# odd and even jump entries. Reject accidental ABI swaps with a valid digest.
_MARKERS = {
    "Copy1": "mov.b @r5+,r0",
    "Copy2": "mov.w @r5+,r0",
    "Copy4": "mov.l @r5+,r0",
    "Copy32": "movca.l r0,@r4",
    "Set1": "mov.b r5,@r4",
    "Set2": "mov.w r5,@r4",
    "Set4": "mov.l r5,@r4",
    "Set8": "fmov fr0,@r4",
    "Set32": "movca.l r0,@r1",
    "SlowMvn": "mov.l r4,@-r15",
    "QuickMvn": "mov #64,r3",
    "QuickEven": "mov.l @(r0,r2),r0 (delay slot)",
    "QuickOdd": "mov.l @(r0,r2),r3 (delay slot)",
    "Memcpy": "mov.l r13,@-r15",
    "Memset": "mov.b r5,@r0",
    "Strlen": "mov r5,r0 (delay slot)",
    "Strncmp": "mov r5,r7 (delay slot)",
    "Strncpy": "mov r1,r5 (delay slot)",
    "DiffCount": "sub r4,r0 (delay slot)",
    "MicroToCount": "mov #100,r5",
}


def bind(source, entries):
    """Validate the complete group before inserting any normal-entry handlers."""
    edits = {}
    for item in entries:
        op, pc, table = item.op, item.entry, item.table
        if op not in _PATHS or not 0 < pc <= 0xffffffff or pc & 1:
            raise ValueError(f"invalid native bulk binding {op!r}")
        pos, body = sdk._locate(source, pc, item.fp0)
        if sdk._digest(body) != item.digest or "try_bulk(" in body:
            raise ValueError(f"unreviewed native bulk body at {pc:#010x}")
        if tuple(sdk._CHARGE.findall(body)) != tuple(map(str, _PATHS[op])):
            raise ValueError(f"unexpected cycle charges for {op} at {pc:#010x}")
        if _MARKERS[op] not in re.findall(r"// 0x[0-9a-f]{8}: ([^\r\n]+)", body):
            raise ValueError(f"unexpected instruction for {op} at {pc:#010x}")
        polls = {"QuickEven": 1, "QuickOdd": 1, "Memcpy": 7, "Strncpy": 3,
                 "DiffCount": 1, "MicroToCount": 1}
        if body.count("deliver_irq(c, m)") != polls.get(op, 2):
            raise ValueError(f"unexpected IRQ polls for {op} at {pc:#010x}")
        if op in {"QuickMvn", "QuickEven", "QuickOdd"}:
            if (not 0 < table <= 0xffffffbc or table & 3 or
                    body.count(f"c.r[3] = 0x{table:08x}u;") != 1):
                raise ValueError(f"unverified jump table for {op} at {pc:#010x}")
        elif table:
            raise ValueError(f"unexpected jump table for {op}")
        addr = f"0x{pc:08x}u"
        expr = addr if item.fp0 else "resume_pc ? resume_pc : " + addr
        poll = "    if (c.cycles >= c.next_event) { c.pc = " + expr + "; deliver_irq(c, m); }"
        line = re.search("^" + re.escape(poll) + r"\r?\n", body, re.MULTILINE)
        if not line or "c.cycles" in body[:line.start()]:
            raise ValueError(f"unverified entry poll at {pc:#010x}")
        offset = pos + line.end()
        if offset in edits:
            raise ValueError(f"duplicate native bulk entry at {pc:#010x}")
        prefix = "::dream::native::bulk::"
        newline = "\r\n" if "\r\n" in body else "\n"
        edits[offset] = (f"    if (!resume_pc && {prefix}try_bulk(c, m, "
                         f"{prefix}Op::{op}, 0x{table:08x}u)) return;{newline}")
    if not edits:
        return source
    header = '#include "native/system/bulk.h"'
    parts = [] if header in source else [header + ("\r\n" if "\r\n" in source else "\n")]
    start = 0
    for offset, text in sorted(edits.items()):
        parts.extend((source[start:offset], text))
        start = offset
    return "".join(parts) + source[start:]
