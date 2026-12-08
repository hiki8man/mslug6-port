#!/usr/bin/env python3
"""Prepare the Metal Slug 6 (Atomiswave, ax3001) assets for the recomp build.

Reads the MAME-format romset (mslug6.zip contents), decodes the Atomiswave ROM
board cipher with the key MAME lists for this cartridge (0x82), verifies the
boot header, and writes:

  decrypted/ax3001p01.fmem1.dec      EPR flash, 8 MiB  (cart offset 0x00000000)
  decrypted/ax3001m01.mrom1.dec      MPR mask ROM 1    (cart offset 0x02000000)
  decrypted/ax3002m01.mrom2.dec      MPR mask ROM 2    (cart offset 0x04000000)
  decrypted/ax3003m01.mrom3.dec      MPR mask ROM 3    (cart offset 0x06000000)
  decrypted/ax3004m01.mrom4.dec      MPR mask ROM 4    (cart offset 0x0A000000)
  recomp/games/mslug6/extracted/mslug6_payload.bin
                                     EPR[0x100 .. 0x100+size], loaded at 0x8C010000

Nothing here is derived from Sega code: the cipher tables are the public MAME
implementation (BSD-3-Clause, Olivier Galibert / Andreas Naive) and the key comes
from the same open romset definition.

usage:
  python prepare_ms6.py --roms <dir with ax3001*.mrom*/fmem1> [--root <repo root>]
  python prepare_ms6.py --roms <dir> --list        # only report what is there
"""
import argparse
import hashlib
import pathlib
import sys
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from awdec import AWCipher  # noqa: E402

KEY = 0x82
# CRC32 of the raw chips in MAME's "mslug6" set (src/mame/sega/dc_atomiswave.cpp). They identify
# the dump, so a set that matches is the one this port's config was measured on.
CHIPS = [
    ("ax3001p01.fmem1", "ax3001p01.fmem1.dec", 0x00000000, 0xAF67DBCE),
    ("ax3001m01.mrom1", "ax3001m01.mrom1.dec", 0x02000000, 0xE56417EE),
    ("ax3002m01.mrom2", "ax3002m01.mrom2.dec", 0x04000000, 0x1BE3BBC1),
    ("ax3003m01.mrom3", "ax3003m01.mrom3.dec", 0x06000000, 0x4FE37370),
    ("ax3004m01.mrom4", "ax3004m01.mrom4.dec", 0x0A000000, 0x2F4C4C6F),
]
EXPECTED_EPR_SIZE = 0x800000
PAYLOAD_OFFSET = 0x100
FS_MAGIC = b"G1ROM FILESYSTEM"


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def list_g1rom(mpr: bytes) -> int:
    """Print the G1ROM filesystem records (64 bytes each) that the cart exposes to the game."""
    if mpr[:16] != FS_MAGIC:
        print(f"MPR area does not start with {FS_MAGIC!r}: {mpr[:16]!r}", file=sys.stderr)
        return 1
    count = int.from_bytes(mpr[0x10:0x14], "little")
    print(f"\nG1ROM filesystem: {count} records")
    for index in range(1, min(count, 0x400)):
        rec = mpr[index * 64:(index + 1) * 64]
        attr = rec[7]
        offset = int.from_bytes(rec[8:12], "little")
        size = int.from_bytes(rec[12:16], "little")
        name = rec[16:32].split(b"\x00")[0].decode("ascii", "replace")
        kind = "dir " if attr == 0x40 else "file"
        print(f"  {index:3d} {kind} {offset:#010x} {size:>10,}  {name}")
    return 0


def read_header(epr: bytes) -> dict:
    """Parse the Atomiswave boot header (see kofxi-port docs/architecture/executable)."""
    def u32(off):
        return int.from_bytes(epr[off:off + 4], "little")

    return {
        "system": epr[0x00:0x10].decode("ascii", "replace").strip("\x00 "),
        "publisher": epr[0x10:0x20].decode("ascii", "replace").strip("\x00 "),
        "title": epr[0x30:0x50].decode("ascii", "replace").strip("\x00 "),
        "date": epr[0x50:0x58].decode("ascii", "replace").strip("\x00 "),
        "mpr_offset": u32(0x58),
        "load_offset": u32(0x60),
        "game_pc": u32(0x64),
        "program_size": u32(0x68),
        "test_pc": u32(0x6C),
    }


def main() -> int:
    root = pathlib.Path(__file__).resolve().parents[1]
    ap = argparse.ArgumentParser()
    ap.add_argument("--roms", required=True, help="directory holding the extracted mslug6 chips")
    ap.add_argument("--root", default=str(root), help="port tree root (default: parent of tools/)")
    ap.add_argument("--list", action="store_true", help="only verify the chips and print the header")
    ap.add_argument("--fs", action="store_true", help="also print the cart's G1ROM file records")
    args = ap.parse_args()

    port = pathlib.Path(args.root).resolve()
    roms = pathlib.Path(args.roms).resolve()
    dec_dir = port / "decrypted"
    extracted = port / "recomp" / "games" / "mslug6" / "extracted"

    missing = [src for src, _, _, _ in CHIPS if not (roms / src).is_file()]
    if missing:
        print("missing chips in %s: %s" % (roms, ", ".join(missing)), file=sys.stderr)
        return 2

    cipher = AWCipher(KEY)
    dec_dir.mkdir(parents=True, exist_ok=True)
    header = None
    bad_crc = []
    for src, dst, cart_off, crc in CHIPS:
        raw = (roms / src).read_bytes()
        if src.endswith(".fmem1") and len(raw) != EXPECTED_EPR_SIZE:
            print(f"{src}: unexpected size {len(raw):#x}", file=sys.stderr)
            return 2
        actual_crc = zlib.crc32(raw) & 0xFFFFFFFF
        if actual_crc != crc:
            bad_crc.append((src, actual_crc, crc))
        if args.list:
            print(f"{src:20s} {len(raw):>10,} bytes  cart+{cart_off:#010x}  "
                  f"crc32 {actual_crc:08x}  sha256 {sha256(raw)[:16]}...")
            if src.endswith(".fmem1"):
                header = read_header(cipher.decrypt_bytes(raw))
            continue
        dec = cipher.decrypt_bytes(raw)
        (dec_dir / dst).write_bytes(dec)
        print(f"{dst:24s} {len(dec):>10,} bytes  cart+{cart_off:#010x}  "
              f"sha256 {sha256(dec)[:16]}...")
        if src.endswith(".fmem1"):
            header = read_header(dec)

    if bad_crc:
        for src, got, want in bad_crc:
            print(f"{src}: CRC32 {got:08x} is not the set's {want:08x}", file=sys.stderr)
        print("this is a different dump, a modified set, or a corrupted file; the translation was\n"
              "measured on the set above, so a mismatch means the emitted code need not match",
              file=sys.stderr)
        return 1

    if header is None:
        return 1
    if not header["system"].startswith("SYSTEM_X_APP"):
        print(f"not an Atomiswave boot header: {header['system']!r} (wrong key?)", file=sys.stderr)
        return 1

    print("\nboot header")
    for k, v in header.items():
        print(f"  {k:13s} {v:#010x}" if isinstance(v, int) else f"  {k:13s} {v}")

    if args.list:
        return 0

    size = header["program_size"]
    if header["load_offset"] != PAYLOAD_OFFSET:
        print(f"unexpected load offset {header['load_offset']:#x}", file=sys.stderr)
        return 1
    epr = (dec_dir / "ax3001p01.fmem1.dec").read_bytes()
    if PAYLOAD_OFFSET + size > len(epr):
        print("program size exceeds the EPR flash", file=sys.stderr)
        return 1
    extracted.mkdir(parents=True, exist_ok=True)
    payload = epr[PAYLOAD_OFFSET:PAYLOAD_OFFSET + size]
    (extracted / "mslug6_payload.bin").write_bytes(payload)
    print(f"\n{extracted / 'mslug6_payload.bin'}: {len(payload):,} bytes, "
          f"sha256 {sha256(payload)}")
    print(f"  load_address = {header['game_pc']:#010x}  entry = {header['game_pc']:#010x}")
    if args.fs:
        return list_g1rom((dec_dir / "ax3001m01.mrom1.dec").read_bytes())
    return 0


if __name__ == "__main__":
    sys.exit(main())
