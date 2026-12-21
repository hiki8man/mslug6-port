"""Merge --coverage logs from one linked image into reviewable SH-4 function candidates."""

import argparse
import csv
from pathlib import Path
import re


RANGES = ("block", "interp")
KINDS = (*RANGES, "call", "jump", "return", "rte", "exception", "missing", "resume", "seed")


def hex_value(text):
    if not re.fullmatch(r"0[xX][0-9a-fA-F]+", text):
        raise ValueError(f"expected a hexadecimal value, got {text!r}")
    return int(text, 16)


def header(fields):
    if len(fields) != 6 or fields[:2] != ["#", "aw-coverage-v1"]:
        raise ValueError("expected # aw-coverage-v1 GAMEID LINKBASE IMAGESIZE IMAGEHASH")
    base, size, digest = map(hex_value, fields[3:])
    if not size or base + size > 1 << 32:
        raise ValueError("invalid linked image range")
    return fields[2], base, size, digest


def record(fields, image, events):
    if len(fields) != 4 or fields[0] not in KINDS:
        raise ValueError("expected a known event kind, address, end or source, and frame")
    kind, addr, other, frame = fields
    addr, other = hex_value(addr), hex_value(other)
    if not re.fullmatch("[0-9]+", frame):
        raise ValueError(f"invalid frame {frame!r}")
    frame = int(frame)
    if addr >= 1 << 32 or other >= 1 << 32:
        raise ValueError("address out of range")
    if kind in RANGES and ((addr | other) & 1 or other <= addr):
        raise ValueError("expected an increasing, halfword-aligned range")
    if kind == "seed":
        _, base, size, _ = image
        if addr & 1 or not base <= addr < base + size:
            raise ValueError("expected an aligned seed in the linked image")
    key = addr, other
    events[kind][key] = min(frame, events[kind].get(key, frame))


def merge(paths):
    image = None
    events = {kind: {} for kind in KINDS}
    for path in paths:
        seen = False
        with path.open(encoding="utf-8-sig") as stream:
            for line_no, line in enumerate(stream, 1):
                fields = line.split()
                try:
                    # A restart can append a fresh header to the same file.
                    if line_no == 1 or fields[:1] == ["#"]:
                        current = header(fields)
                        if image is not None and current != image:
                            raise ValueError("game or linked image differs from the first header")
                        image = current
                    else:
                        record(fields, image, events)
                        seen = True
                except ValueError as error:
                    raise ValueError(f"{path}:{line_no}: {error}") from error
        if not seen:
            raise ValueError(f"{path}: no coverage events")
    return image, events


def extent(ranges):
    """Count contiguous ranges and unique halfwords without expanding the program image."""
    count = size = end = 0
    for start, stop in sorted(ranges):
        if not count or start > end:
            count += 1
        if stop > end:
            size += stop - max(start, end)
            end = stop
    return count, size // 2


def write_candidates(path, image, events):
    game, base, size, digest = image
    # Only the runtime knows which call targets survived its discovery filters.
    seeds = {}
    for (addr, _), frame in events["seed"].items():
        seeds[addr] = min(frame, seeds.get(addr, frame))
    with path.open("w", encoding="utf-8") as out:
        print(f"# {game} base={base:#010x} size={size:#x} hash={digest:#x}", file=out)
        print("[functions]\nextra = [", file=out)
        for addr, frame in sorted(seeds.items()):
            print(f"    0x{addr:08X},  # first frame {frame}", file=out)
        print("]", file=out)
    return len(seeds)


def write_report(path, events):
    with path.open("w", encoding="utf-8", newline="") as out:
        rows = csv.writer(out)
        rows.writerow(["kind", "address", "end_or_from", "first_frame"])
        for kind, entries in events.items():
            for (addr, other), frame in sorted(entries.items()):
                rows.writerow([kind, f"0x{addr:08X}", f"0x{other:08X}", frame])


def summarize(events):
    print("kind        records  first_frame   ranges   halfwords")
    for kind, entries in events.items():
        first = min(entries.values(), default="-")
        count, words = extent(entries) if kind in RANGES else ("-", "-")
        print(f"{kind:<10} {len(entries):>8} {first:>12} {count:>8} {words:>11}")
    count, words = extent(events["block"].keys() | events["interp"].keys())
    print(f"union      {'-':>8} {'-':>12} {count:>8} {words:>11}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    parser.add_argument("--out", required=True, type=Path, help="candidate TOML file for review")
    parser.add_argument("--report", type=Path, help="CSV of unique ranges and transfers with "
                        "their earliest observed frame across all input runs")
    args = parser.parse_args()
    try:
        paths = {path.resolve() for path in args.logs}
        for path in (args.out, args.report):
            if path is not None:
                if path.resolve() in paths:
                    parser.error("outputs must be separate from each other and from input logs")
                paths.add(path.resolve())
        image, events = merge(args.logs)
        candidates = write_candidates(args.out, image, events)
        if args.report:
            write_report(args.report, events)
        print(f"{image[0]}: {candidates} unique seed candidates written to {args.out}")
        summarize(events)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
