"""Read-only Windows AWSTATE v1 diagnostics. Never restores or rewrites a slot."""
import argparse
from dataclasses import dataclass, field
import hashlib
import json
from pathlib import Path
import struct
import zlib


HEADER = struct.Struct("<8sIQ5I")
FRAME = struct.Struct("<4sIQ6I")


class InvalidState(ValueError):
    pass


def require(ok, message):
    if not ok:
        raise InvalidState(message)


def validate_size(name, raw, packed, limit):
    # The bundled miniz mz_compressBound as enforced by slot_store.cpp.
    # mz_ulong is a 32-bit unsigned long on both Windows targets.
    bound = max(128 + (raw * 110 & 0xffffffff) // 100,
                128 + raw + (raw // (31 * 1024) + 1) * 5)
    require(0 < raw <= limit and 0 < packed <= bound, f"{name}: invalid lengths")


def inflate(name, packed, size):
    decoder = zlib.decompressobj()
    try:
        data = decoder.decompress(packed, size + 1)
    except zlib.error as exc:
        raise InvalidState(f"{name}: zlib error ({exc})") from exc
    require(len(data) == size, f"{name}: decoded length mismatch")
    require(decoder.eof and not decoder.unused_data and not decoder.unconsumed_tail,
            f"{name}: incomplete stream or trailing compressed data")
    return data


def preview(data):
    # Mirror SlotFrame::decode, including its rules for blank and offscreen frames.
    require(len(data) >= FRAME.size, "video: truncated VID1 header")
    tag, flags, frame, w, h, address, modulus, fmt, concat = FRAME.unpack_from(data)
    require(tag == b"VID1" and not flags & ~15, "video: invalid VID1 tag or flags")
    require(0 < w <= 2560 and 0 < h <= 1920 and address <= 0xffffff and
            modulus <= 2044 and fmt <= 3 and concat <= 7, "video: invalid framebuffer")
    visible = bool(flags & 1) and not flags & 8
    pixels = len(data) - FRAME.size
    if visible:
        require(flags & 4 and pixels == w * h * 4, "video: invalid visible pixel data")
    else:
        require(not flags & 2 and not pixels, "video: pixels or offscreen flag on hidden frame")
    return dict(frame=frame, width=w, height=h, flags=flags, visible=visible,
                address=address, modulus=modulus, format=fmt, concat=concat, pixel_bytes=pixels)


@dataclass
class Inspection:
    report: dict
    streams: dict = field(default_factory=dict)
    sections: dict = field(default_factory=dict)


def machine_prefix(result):
    """Current Windows local full-slot prefix only. Stop at the first opaque struct."""
    data = memoryview(result.streams["machine"])
    pos = 0

    def take(name, size):
        nonlocal pos
        require(pos + size <= len(data), f"machine: truncated {name} at {pos}")
        start = pos
        pos += size
        result.sections[name] = data[start:pos]
        return data[start:pos]

    def word(name):
        return struct.unpack("<I", take(name, 4))[0]

    pc = word("continuation")
    require(not pc & 1 and (pc & 0xdc000000 == 0x8c000000 or pc & 0xfc000000 == 0x0c000000),
            "machine: invalid SH-4 continuation address")
    ctx = take("sh4", 296)  # Ctx size is asserted in runtime/sh4/ctx.h.
    cycles, next_event = struct.unpack_from("<QQ", ctx, 280)
    # System::capture -> DcMemory::capture, including both legacy console banks.
    banks = {}
    for name, size in (("ram", 16 << 20), ("vram", 8 << 20), ("aram", 8 << 20),
                       ("bios", 2 << 20), ("flash", 128 << 10), ("ocram", 8 << 10)):
        bank = take(name, size)
        banks[name] = dict(offset=pos - size, size=size, sha256=hashlib.sha256(bank).hexdigest())
    take("sq", 64)
    take("qacr", 8)
    take("ccn", 64)
    take("exception_registers", 12)
    take("utlb", 3 * 64 * 4)
    require(word("utlb_hit") < 64, "machine: invalid UTLB index")

    # Scheduler::capture preserves registration order and duplicate names.
    scheduler_offset = pos
    count = word("event_count")
    require(count <= 4096, f"machine: invalid scheduler count at {scheduler_offset}")
    events = []
    for i in range(count):
        size = word(f"event[{i}].length")
        require(size <= 4096, f"machine: invalid event[{i}] length at {pos - 4}")
        name = bytes(take(f"event[{i}].name", size)).decode("utf-8", "surrogateescape")
        deadline, = struct.unpack("<Q", take(f"event[{i}].deadline", 8))
        events.append(dict(name=name, deadline=deadline))
    now, = struct.unpack("<Q", take("scheduler_now", 8))

    # Checkpoint::keep serializes these scalar fields without inter-field padding.
    take("intc", 4 * 2 + 4)
    take("tmu_registers", 6 * 4 + 3 * 2 + 2)
    for i in range(3):
        shift, running = struct.unpack("<IB", take(f"tmu[{i}]", 5))
        require(shift in (4, 6, 8, 10, 12) and running <= 1,
                f"machine: invalid TMU channel {i} at {pos - 5}")
    take("tmu_bases", 3 * 8)
    take("holly", 12 * 4)
    spg = take("spg", 7 * 4 + 1 + 8 + 4 + 2 + 8)
    clock, line_cycles, line, vsync, fieldnum, frames = struct.unpack_from("<BQIBBQ", spg, 28)
    require(max(clock, vsync, fieldnum) <= 1, f"machine: invalid SPG flags at {pos - len(spg)}")
    require(pos < len(data), "machine: missing device tail")
    result.sections["opaque_tail"] = data[pos:]
    return dict(layout="aw-v1-prefix", next_pc=f"{pc:08x}", cycles=cycles, next_event=next_event,
                banks=banks, scheduler_offset=scheduler_offset, events=events, now=now,
                rtc_event=any(event["name"] == "rtc" for event in events),
                spg=dict(frames=frames, scanline=line, line_cycles=line_cycles),
                opaque_tail=dict(offset=pos, size=len(data) - pos))


def inspect(path, expected=None):
    """An explicit trusted identity selects the known AW v1 machine prefix."""
    report = dict(file=path.name, errors=[], identity_check="not_requested",
                  machine_layout="unexamined")
    result = Inspection(report)
    try:
        with path.open("rb") as stream:
            header = stream.read(HEADER.size)
            require(len(header) == HEADER.size, "header: truncated")
            magic, version, identity, ms, mp, vs, vp, crc = HEADER.unpack(header)
            require(magic == b"AWSTATE\0", "header: invalid magic")
            report["version"] = version
            require(version == 1, "header: unsupported version")
            report["identity"] = f"{identity:016x}"
            if expected is not None:
                report["expected"] = f"{expected:016x}"
                report["identity_check"] = "match" if identity == expected else "mismatch"
            report["sizes"] = dict(machine=ms, packed_machine=mp, video=vs, packed_video=vp)
            validate_size("machine", ms, mp, 64 << 20)
            validate_size("video", vs, vp, 128 << 20)
            require(stream.seek(0, 2) == HEADER.size + mp + vp, "container: length mismatch")
            stream.seek(HEADER.size)
            machine, video = stream.read(mp), stream.read(vp)
            require(len(machine) == mp and len(video) == vp and not stream.read(1),
                    "container: length changed while reading")
        actual = zlib.crc32(video, zlib.crc32(machine, zlib.crc32(header[:36])))
        report["crc32"] = dict(stored=f"{crc:08x}", computed=f"{actual:08x}")
        require(actual == crc, "container: CRC32 mismatch")
        if report["identity_check"] == "mismatch":
            return result
        for name, packed, size in (("machine", machine, ms), ("video", video, vs)):
            decoded = inflate(name, packed, size)
            result.streams[name] = decoded
            report[name + "_sha256"] = hashlib.sha256(decoded).hexdigest()
        report["preview"] = preview(result.streams["video"])
        if expected is not None:
            report["machine_layout"] = "unknown_or_invalid"
            report["machine"] = machine_prefix(result)
            report["machine_layout"] = "prefix_only"
    except (OSError, InvalidState) as exc:
        report["errors"].append(str(exc))
    return result


def first_difference(a, b):
    """First differing index, including the first missing element."""
    stop = min(len(a), len(b))
    for start in range(0, stop, 65536):
        end = min(start + 65536, stop)
        if a[start:end] != b[start:end]:
            return next(i for i in range(start, end) if a[i] != b[i])
    return stop if len(a) != len(b) else None


def compare(left, right):
    if any(x.report["errors"] or x.report["identity_check"] == "mismatch" for x in (left, right)):
        return dict(skipped="failed checks")
    diff = dict(same_identity=left.report["identity"] == right.report["identity"],
                first_byte={k: first_difference(left.streams[k], right.streams[k])
                            for k in ("machine", "video")})
    if not (left.sections and right.sections):
        return diff
    names = [[e["name"] for e in x.report["machine"]["events"]] for x in (left, right)]
    diff["first_event_name"] = first_difference(*names)
    sections = {}
    for name, a in left.sections.items():
        if name in right.sections:
            offset = first_difference(a, right.sections[name])
            if offset is not None:
                sections[name] = offset
    diff["first_byte_per_changed_section"] = sections
    if "ram" in sections:
        diff["first_ram_p1_address"] = f"{0x8c000000 + sections['ram']:08x}"
    return diff


def identity(text):
    if len(text) != 16 or any(ch not in "0123456789abcdefABCDEF" for ch in text):
        raise argparse.ArgumentTypeError("expected 16 hexadecimal digits")
    return int(text, 16)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("slot", type=Path)
    parser.add_argument("other", type=Path, nargs="?", help="compare two saved files")
    parser.add_argument("--identity", type=identity,
                        help="trusted AW v1 build identity for both slots, enables prefix checks")
    parser.add_argument("--other-identity", type=identity,
                        help="separate trusted AW v1 build identity for the second slot")
    args = parser.parse_args(argv)
    if args.other_identity is not None and (args.identity is None or not args.other):
        parser.error("--other-identity requires --identity and two slots")
    files = [inspect(args.slot, args.identity)]
    output = {}
    if args.other:
        files.append(inspect(args.other, args.identity if args.other_identity is None
                             else args.other_identity))
        output["comparison"] = compare(*files)
    output["slots"] = [item.report for item in files]
    print(json.dumps(output, indent=2))
    if any(r["errors"] for r in output["slots"]):
        return 1
    return 2 if any(r["identity_check"] == "mismatch" for r in output["slots"]) else 0


if __name__ == "__main__":
    raise SystemExit(main())
