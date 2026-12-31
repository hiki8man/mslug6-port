"""Opt-in syFbr/syMng register, scan and yield fragments (issue timing v1).

The adapter supplies reviewed function digests, never guessed by name. Guest
constants come from the verified translation, not a framework address map.
"""
from dataclasses import dataclass
import re

if __package__:
    from . import native_sdk as sdk
else:
    import native_sdk as sdk


@dataclass(frozen=True)
class Switch:
    entry: int
    digest: str
    kind: str  # Fiber, Task02, Task3, Task4 or Yield
    symbol: str = ""


_NS = "::dream::native::system::"


def _position(body, marker):
    if body.count(marker) != 1:
        raise ValueError(f"expected one switch anchor {marker!r}")
    return body.index(marker)


def _label(pc):
    return f"L_{pc:08x}"


def _after_label(body, pc):
    anchor = f"\n{_label(pc)}:"
    return _position(body, anchor) + len(anchor)


def _verify(body, charges, polls):
    actual = [int(x) for x in re.findall(r"c\.cycles \+= (\d+);", body)]
    if actual != charges or body.count("deliver_irq(c, m)") != polls:
        raise ValueError("unexpected switch timing or IRQ polls")
    if _NS + "try_" in body.replace(_NS + "try_empty_scan(", ""):
        raise ValueError("duplicate switch replacement")


def _fiber(body, entry):
    _verify(body, [91, 23, 25, 1, 9, 11, 7, 6, 1, 8, 23, 62, 8], 2)
    for start, end, op, charges in ((0x104, 0x196, "restore", [8, 23, 62]),
                                    (0x16, 0xc8, "save", [91, 23])):
        a = _position(body, f"    // 0x{entry + start:08x}:")
        b = _position(body, f"    // 0x{entry + end:08x}:")
        span = body[a:b]
        if (not body[:a].rstrip().endswith("c.r[0] = m.read32(c.gbr + 0u);")
                or list(map(int, re.findall(r"c\.cycles \+= (\d+);", span))) != charges
                or re.search(r"\nL_|deliver_irq|call_indirect|goto ", span)):
            raise ValueError(f"unexpected syFbr {op} region")
        body = (body[:a] + f"    if (!{_NS}try_{op}_fiber(c, m)) {{\n"
                + span + "    }\n" + body[b:])
    return body


def _scan(body, entry, kind):
    _verify(body, [7, 17 if kind == "Task02" else 11, 1, 2, 9, 4, 4, 4, 1, 7], 2)
    loop, callback, tail, reg, index = {
        "Task02": (0x12, 0x34, 0x54, 2, 0),
        "Task3": (0x10, 0x26, 0x46, 3, 3),
        "Task4": (0x10, 0x2c, 0x4c, 3, 4),
    }[kind]
    a = _after_label(body, entry + loop)
    b = _after_label(body, entry + callback)
    c = _after_label(body, entry + tail)
    if not a < b < c or "call_indirect(" not in body[b:c] or "deliver_irq(" not in body[b:c]:
        raise ValueError("unexpected syMng callback or loop")
    literal, = re.findall(rf"c\.r\[{reg}\] = 0x([0-9a-f]{{8}})u;", body[a:b])
    base = int(literal, 16) - index * 128
    if base <= 0 or base % 4:
        raise ValueError("invalid syMng table")
    branch = (f"\n    {{\n"
              f"        const auto step = {_NS}try_scan_slots(c, m, 0x{base:08x}u, "
              f"{_NS}ScanKind::{kind});\n"
              f"        if (step == {_NS}ScanStep::Callback) goto {_label(entry + callback)};\n"
              f"        if (step == {_NS}ScanStep::Done) goto {_label(entry + tail)};\n"
              f"    }}")
    return body[:a] + branch + body[a:]


def _yield(body, entry):
    _verify(body, [9, 1, 6, 1, 9, 13, 11, 7], 1)
    a = _after_label(body, entry)
    b = _after_label(body, entry + 0x26)
    end = _position(body, f"    // 0x{entry + 0x36:08x}: jsr @r1")
    marker = "    c.cycles += 13;"
    pos = body.index(marker, end) + len(marker)
    literals = re.findall(r"c\.r\[(\d+)\] = (0x[0-9a-f]{8}u);", body[b:end])
    if [reg for reg, _ in literals] != ["2", "8", "1"]:
        raise ValueError("unexpected syMng yield constants")
    args = ", ".join(value for _, value in literals)
    return (body[:a] + f"\n    if ({_NS}try_prepare_yield(c, m, {args})) goto sy_timer;"
            + body[a:pos] + "\nsy_timer:" + body[pos:])


def bind_switch(source, sites):
    """Apply the adapter's sites for one source file. An unverified site fails the build."""
    headers = set()
    nl = "\r\n" if "\r\n" in source else "\n"
    for site in sites:
        symbol = site.symbol or f"fn_{site.entry:08x}"
        pos, body = sdk._locate_symbol(source, symbol, False)
        if sdk._digest(body) != site.digest:
            raise ValueError(f"{symbol}: unverified switch translation")
        length = len(body)
        body = body.replace("\r\n", "\n")
        if "deliver_irq(c, m)" not in body[:_after_label(body, site.entry)]:
            raise ValueError("missing entry IRQ poll")
        if site.kind == "Fiber":
            new = _fiber(body, site.entry)
            headers.add("fiber")
        elif site.kind == "Yield":
            new = _yield(body, site.entry)
            headers.add("manager")
        elif site.kind in ("Task02", "Task3", "Task4"):
            new = _scan(body, site.entry, site.kind)
            headers.add("manager")
        else:
            raise ValueError(f"unknown switch kind {site.kind!r}")
        source = source[:pos] + new.replace("\n", nl) + source[pos + length:]
    return "".join(f'#include "native/system/{h}.h"{nl}' for h in sorted(headers)) + source
