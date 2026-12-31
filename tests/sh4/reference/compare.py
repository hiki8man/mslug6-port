"""Compare AW and the independent SH-4 model on one or two builds."""
import argparse
import hashlib
import struct
import subprocess
import sys
from pathlib import Path


# Digests of the original synthetic streams, little-endian output words only.
# The two implementations intentionally have different baselines.
EXPECTED = {
    "AW": "0927e9f739dedef26766567a616d995ffe513cbb55600e448ffc5feda90adee7",
    "REF": "7a18763e2548275a4d01b159be0e48833c3627bedd599c78f83264b08499a747",
}
OPS = {"FIPR": 4096, "FTRV": 16384, "FTRV_2D": 16384, "FSCA": 131072, "FSRRA": 4096}


def measure(path, bench):
    cmd = [path.resolve(), "--raw"]
    if bench:
        print(f"Benchmarking {path}", file=sys.stderr, flush=True)
        cmd.append("--bench")
    raw = subprocess.check_output(cmd)
    if len(raw) != 1 + sum(OPS.values()) * 16 or raw[0] not in (4, 8):
        raise SystemExit(f"Unexpected result format from {path}")
    stream = {}
    offset = 1
    for op, count in OPS.items():
        for rounding in ("RZ", "RN"):
            for impl in EXPECTED:
                stream[op, rounding, impl] = raw[offset:offset + count * 4]
                offset += count * 4
    return raw[0] * 8, stream


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("first", type=Path)
    parser.add_argument("second", type=Path, nargs="?")
    parser.add_argument("--bench", action="store_true", help="also time RN batches")
    args = parser.parse_args()
    bits, first = measure(args.first, args.bench)
    if args.second:
        other_bits, second = measure(args.second, args.bench)
        if bits == other_bits:
            parser.error("pass one 32-bit and one 64-bit executable for a cross-check")
        for key, left in first.items():
            right = second[key]
            if left != right:
                idx = next(i for i, (x, y) in enumerate(zip(left, right)) if x != y) // 4
                a, b = (struct.unpack_from("<I", data, 4 * idx)[0] for data in (left, right))
                raise SystemExit(f"{' '.join(key)} word {idx} differs "
                                 f"({bits}-bit {a:08x}, {other_bits}-bit {b:08x})")
        print(f"32/64-bit comparison passed for {sum(OPS.values()) * 2:,} words per implementation")
    print("AW vs REF    mode      words   zero-sign    other")
    for op, count in OPS.items():
        for rm in ("RZ", "RN"):
            aw, ref = (struct.unpack(f"<{count}I", first[op, rm, k]) for k in EXPECTED)
            zeros = other = 0
            for a, b in zip(aw, ref):
                if a != b:
                    if (a | b) & 0x7fffffff:
                        other += 1
                    else:
                        zeros += 1
            print(f"{op:<12} {rm:>4} {count:>10} {zeros:>11} {other:>8}")
    for impl, expected in EXPECTED.items():
        digest = hashlib.sha256()
        for (_, _, kind), data in first.items():
            if kind == impl:
                digest.update(data)
        if digest.hexdigest() != expected:
            raise SystemExit(f"{impl} output changed (SHA-256 {digest.hexdigest()})")
    print("Both output streams match their independent baselines.")


if __name__ == "__main__":
    main()
