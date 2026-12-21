"""Compare two --frame-trace CSVs and report the first divergent VBlank."""

import argparse
import csv
from itertools import zip_longest
from pathlib import Path
import re


FIELDS = "frame,cycles,pc,cpu,irq,ram,vram,aram,arm,pvr,draws,ta,samples,pcm".split(",")
DECIMAL = {"frame", "cycles", "draws", "samples"}
NUMBER = {10: re.compile("[0-9]+"), 16: re.compile("[0-9a-fA-F]+")}


def frames(path, start, stop):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        rows = csv.reader(stream, strict=True)
        if next(rows, None) != FIELDS:
            raise ValueError(f"{path}: expected header {','.join(FIELDS)}")
        previous = None
        for row in rows:
            where = f"{path}:{rows.line_num}"
            if len(row) != len(FIELDS):
                raise ValueError(f"{where}: expected {len(FIELDS)} columns, got {len(row)}")
            values = {}
            for field, raw in zip(FIELDS, row):
                base = 10 if field in DECIMAL else 16
                if not NUMBER[base].fullmatch(raw):
                    raise ValueError(f"{where}: invalid {field} value {raw!r}")
                values[field] = int(raw, base)
            frame = values["frame"]
            if previous is not None and frame != previous + 1:
                raise ValueError(f"{where}: expected frame {previous + 1}, got {frame}")
            if previous is None and start is not None and frame > start:
                raise ValueError(f"{where}: requested frame {start} missing, starts at {frame}")
            previous = frame
            if start is not None and frame < start:
                continue
            if stop is not None and frame > stop:
                raise ValueError(f"{where}: requested frame {stop} missing, starts at {frame}")
            yield values
            if frame == stop:
                return
        if previous is None or (start is not None and previous < start):
            raise ValueError(f"{path}: no frames in the requested range")
        if stop is not None:
            raise ValueError(f"{path}: ends at frame {previous}, requested through {stop}")


def compare(left, right, start, stop, columns):
    first = None
    for a, b in zip_longest(frames(left, start, stop), frames(right, start, stop)):
        if a is None or b is None:
            path, other = (left, b) if a is None else (right, a)
            raise ValueError(f"{path}: missing frame {other['frame']}")
        frame = a["frame"]
        if frame != b["frame"]:
            raise ValueError(f"misaligned frames: {left} has {frame}, {right} has {b['frame']}")
        if first is None:
            first = frame
        differences = [name for name in columns if a[name] != b[name]]
        if differences:
            print(f"First divergence at frame {frame} ({left} vs {right})")
            for name in differences:
                fmt = "d" if name in DECIMAL else "#x"
                print(f"  {name}: {a[name]:{fmt}} vs {b[name]:{fmt}}")
            return 1
    print(f"Matched {frame - first + 1} frames ({first}..{frame}) on {','.join(columns)}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("left", type=Path)
    parser.add_argument("right", type=Path)
    parser.add_argument("--from-frame", type=int, help="first frame to compare (inclusive)")
    parser.add_argument("--to-frame", type=int, help="last frame to compare (inclusive)")
    parser.add_argument("--columns", help="comma-separated fields, e.g. cpu,ram,pcm. "
                        "Frame alignment and the full CSV format are always checked.")
    args = parser.parse_args()
    start, stop = args.from_frame, args.to_frame
    if any(n is not None and n < 0 for n in (start, stop)):
        parser.error("frame numbers must be nonnegative")
    if start is not None and stop is not None and start > stop:
        parser.error("--from-frame must not exceed --to-frame")
    columns = FIELDS[1:]
    if args.columns is not None:
        columns = [field.strip() for field in args.columns.split(",")]
        if len(set(columns)) != len(columns) or any(c not in FIELDS[1:] for c in columns):
            parser.error(f"choose distinct --columns from {','.join(FIELDS[1:])}")
    try:
        return compare(args.left, args.right, start, stop, columns)
    except (OSError, ValueError, csv.Error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    raise SystemExit(main())
