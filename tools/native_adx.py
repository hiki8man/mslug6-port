"""Bind reviewed ADX channel loops before translation splitting and FMAC cloning."""
from __future__ import annotations

from dataclasses import dataclass
import re
import warnings

if __package__:
    from . import native_sdk as sdk
else:
    import native_sdk as sdk


ADX_593_V1 = "adx-5.93-sh4-issue-v1"


@dataclass(frozen=True)
class Decoder:
    version: str
    entry: int
    loops: tuple[int, ...]  # (mono,) or (left, right), guest PCs
    high: int
    low: int
    resume_digest: str
    fp0_digest: str
    handler: str = "dream::native::audio::decode_adx_block"


# Binary-layout offsets from the reviewed SDK routine entry. The four
# scheduler charges are indexed by (PR,SZ) = (1,1), (1,0), (0,1), (0,0).
_MONO = (("Mono", 0x86, 0x52, (45, 54, 33, 36)),)
_STEREO = (("Left", 0xba, 0x4e, (44, 53, 30, 33)),
           ("Right", 0x14c, 0x4e, (42, 51, 30, 33)))


def _layout(site):
    if site.version != ADX_593_V1:
        raise ValueError("unverified ADX version")
    if type(site.entry) is not int or not 0 < site.entry <= 0xffffffff or site.entry & 1:
        raise ValueError("invalid ADX entry")
    if (not isinstance(site.loops, tuple) or len(site.loops) not in (1, 2) or
            not all(type(pc) is int for pc in site.loops)):
        raise ValueError("expected one mono or two stereo loops")
    layout = _MONO if len(site.loops) == 1 else _STEREO
    if (site.loops != tuple(site.entry + start for _, start, _, _ in layout) or
            site.loops[-1] + layout[-1][2] > 0xffffffff):
        raise ValueError("unexpected ADX loop PCs")
    if (any(type(x) is not int or not 0 < x <= 0xfffffc00 or x & 3 for x in (site.high, site.low))
            or abs(site.high - site.low) < 1024):
        raise ValueError("invalid ADX table addresses")
    if not isinstance(site.handler, str) or not re.fullmatch(
            r"[a-zA-Z_]\w*(?:::[a-zA-Z_]\w*)*", site.handler, re.ASCII):
        raise ValueError("invalid ADX handler")
    return layout


def _timing(loop, costs, fp0, mono):
    charge = f"{costs[3]}u"
    if not fp0:
        charge = ("((c.fpscr & FPSCR_PR) ? "
                  f"((c.fpscr & FPSCR_SZ) ? {costs[0]}u : {costs[1]}u) : "
                  f"((c.fpscr & FPSCR_SZ) ? {costs[2]}u : {costs[3]}u))")
    if (sdk._charges(loop) != ([charge, "1u"] if mono else [charge]) or
            sdk._conditional_costs(loop) != ({1: "taken"} if mono else {})):
        raise ValueError("unexpected ADX issue timing")
    # The native helper rejects PR or SZ. AOT retains all four mode costs.
    return f"{costs[3]}u, {int(mono)}u"


def _loop_edits(body, site, fp0, chan, start, size, costs):
    mono = chan == "Mono"
    pc = site.entry + start
    tail = pc + size
    label = f"L_{pc:08x}"
    marker = f"\n{label}:\n"
    mode = "0" if fp0 else "?"
    if body.count(marker) != 1:
        raise ValueError("missing or duplicate ADX loop label")
    pos = body.index(marker) + 1
    if not fp0 and body[:pos].count(f"case 0x{pc:08x}u: goto {label};") != 1:
        raise ValueError("missing ADX loop resume target")
    edge = ("        if (taken) { if (c.cycles >= c.next_event) "
            f"{{ c.pc = 0x{pc:08x}u; deliver_irq(c, m); }} goto {label}; }}\n    }}\n")
    if body.count(edge) != 1:
        raise ValueError("unverified ADX back edge")
    end = body.index(edge, pos) + len(edge)
    after = ("" if fp0 else f"L_{tail:08x}:\n") + f"    // block 0x{tail:08x} "
    if not body.startswith(after, end):
        raise ValueError("unverified ADX exit")
    loop = body[pos:end]
    dst = 12 if chan == "Right" else 6
    delay = "m.write32(c.r[15], c.r[3]);" if mono else (
        f"c.r[{dst}] += static_cast<std::uint32_t>(2);")
    if (not loop.startswith(f"{label}:\n    // block 0x{pc:08x} fp mode pr={mode} sz={mode}\n")
            or loop.count("const bool taken = !c.t;") != 1
            or not loop.endswith(f"        {delay}\n" + edge)
            or loop.count("deliver_irq(") != 1 or loop.count("goto ") != 1
            or loop.count("// block ") != 1 or loop.count("fp::fmac(") != 4
            or loop.count("fp::ftrc(c.fr[") != 2
            or loop.count(f"m.write16(c.r[{dst}],") != 2
            or loop.count(f"m.read8(c.r[{13 if mono else 10}])") != 1):
        raise ValueError("unexpected ADX loop contract")
    literals = re.findall(r"c\.r\[0\] = 0x([0-9a-f]{8})u;", loop)
    if literals != [f"{site.high:08x}", f"{site.low:08x}"]:
        raise ValueError("unverified ADX table literals")
    charges = _timing(loop, costs, fp0, mono)
    done = f"native_adx_done_{pc:08x}"
    if done in body:
        raise ValueError("duplicate ADX hook")
    # Keep the old label after the hook. Resuming the loop at any iteration
    # must land directly on the original code, without even counting a hit.
    jump = ("    {\n"
            f"        static constexpr ::dream::native::timing::Path adx_path{{{charges}}};\n"
            f"        if (::{site.handler}(c, m, ::dream::native::audio::AdxChannel::{chan}, "
            f"{{0x{site.high:08x}u, 0x{site.low:08x}u}}, adx_path)) goto {done};\n"
            "    }\n")
    return [(pos, jump), (end, f"{done}:;\n")]


def _edits(source, site):
    layout = _layout(site)
    for fp0, digest in ((False, site.resume_digest), (True, site.fp0_digest)):
        pos, raw = sdk._reviewed(source, site.entry, digest, fp0)
        if source.count(raw.split("\n", 1)[0].rstrip("\r")) != 1:
            raise ValueError("ambiguous ADX function definition")
        body = raw.replace("\r\n", "\n")
        nl = "\r\n" if "\r\n" in raw else "\n"
        if body.replace("\n", nl) != raw:
            raise ValueError("mixed ADX line endings")
        mark = f"    // block 0x{site.entry:08x} " if fp0 else f"L_{site.entry:08x}:"
        sdk._check_request_entry(body[:body.index("\n" + mark) + 1],
                                 sdk.Request(site.entry, site.handler, digest, fp0))
        for description in layout:
            for offset, code in _loop_edits(body, site, fp0, *description):
                if nl == "\r\n":
                    offset += body.count("\n", 0, offset)
                yield pos + offset, code.replace("\n", nl)


def bind(source, sites, *, strict=False):
    """Validate every registered body before changing any. A mismatch keeps all on AOT."""
    edits = []
    try:
        seen = set()
        for site in sites:
            edits.extend(_edits(source, site))
            if site.entry in seen:
                raise ValueError("duplicate ADX entry")
            seen.add(site.entry)
    except ValueError as err:
        if strict:
            raise
        warnings.warn(f"ADX kept on AOT: {err}", stacklevel=2)
        return source
    if not edits:
        return source
    parts = []
    last = 0
    for pos, code in sorted(edits):
        parts.extend((source[last:pos], code))
        last = pos
    parts.append(source[last:])
    return "".join(parts)
