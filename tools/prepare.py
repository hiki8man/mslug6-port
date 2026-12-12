#!/usr/bin/env python3
"""Prepare the current single-game project from the owner's local cartridge dump."""
import argparse
from contextlib import nullcontext
import hashlib
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import tomllib
import zipfile
import zlib

from awtool.cartridge import board_cipher, checked_header, load_cartridge, validate_id, verified_chips


def list_g1rom(mpr: bytes) -> None:
    """Display the optional G1ROM directory in the first MPR chip."""
    if len(mpr) < 0x14 or mpr[:16] != b"G1ROM FILESYSTEM":
        raise ValueError("first MPR does not contain a G1ROM directory")
    count = int.from_bytes(mpr[0x10:0x14], "little")
    print(f"\nG1ROM filesystem: {count} records")
    for index in range(1, min(count, 0x400, len(mpr) // 64)):
        rec = mpr[index * 64:(index + 1) * 64]
        offset = int.from_bytes(rec[8:12], "little")
        size = int.from_bytes(rec[12:16], "little")
        name = rec[16:32].split(b"\x00")[0].decode("ascii", "replace")
        kind = "dir " if rec[7] == 0x40 else "file"
        print(f"  {index:3d} {kind} {offset:#010x} {size:>10,}  {name}")


def prepare(root: Path, roms: Path, *, inspect=False, fs=False, decrypted=False) -> None:
    game = root / "game"
    local = root / "local"
    manifest = load_cartridge(game / "cartridge.toml")
    with (game / "game.toml").open("rb") as stream:
        config = tomllib.load(stream)
    if not isinstance(config.get("game"), dict) or not isinstance(config.get("binary"), dict):
        raise ValueError("game.toml requires [game] and [binary] tables")
    game_id = config["game"].get("id")
    validate_id(game_id)
    binary = config["binary"]
    for field in ("entry", "load_address"):
        value = binary.get(field)
        if type(value) is not int or not 0 <= value <= 0xFFFFFFFF or value & 1:
            raise ValueError(f"game.toml: invalid binary.{field}")
    if fs and len(manifest["chips"]) < 2:
        raise ValueError("--fs needs an MPR chip")

    cipher = board_cipher(manifest["key"])
    if not inspect:
        local.mkdir(parents=True, exist_ok=True)
    # Only publish the translation input after every source chip and the header pass.
    with (nullcontext() if inspect else TemporaryDirectory(dir=local)) as temp:
        outputs = []
        for index, (chip, raw) in enumerate(verified_chips(roms, manifest)):
            name, offset = chip["name"], chip["offset"]
            print(f"{name:20s} {len(raw):>10,} bytes  cart+{offset:#010x}  "
                  f"crc32 {chip['crc32']:08x}  sha256 {hashlib.sha256(raw).hexdigest()[:16]}...")
            if not inspect:
                dest = local / "rom" / name
                if dest.exists():
                    if dest.stat().st_size != len(raw) or dest.read_bytes() != raw:
                        raise ValueError(f"{dest}: refusing to replace an existing chip")
                else:
                    staged = Path(temp) / "rom" / name
                    staged.parent.mkdir(exist_ok=True)
                    staged.write_bytes(raw)
                    outputs.append((staged, dest))

            if index == 0 or (index == 1 and fs) or (decrypted and not inspect):
                plain = cipher.decrypt_bytes(raw, base_word=offset // 2)
                if index == 0:
                    header = checked_header(manifest, plain)
                    if header["game_pc"] != binary["entry"]:
                        raise ValueError("game.toml: binary.entry differs from the boot header")
                    begin = header["load_offset"]
                    payload = plain[begin:begin + header["program_size"]]
                if index == 1 and fs:
                    list_g1rom(plain)
                if decrypted and not inspect:
                    staged = Path(temp) / "decrypted" / (name + ".dec")
                    staged.parent.mkdir(exist_ok=True)
                    staged.write_bytes(plain)
                    outputs.append((staged, local / "decrypted" / staged.name))

        print("\nboot header")
        for key, value in header.items():
            print(f"  {key:13s} {value:#010x}" if isinstance(value, int) else f"  {key:13s} {value}")
        if inspect:
            return

        target = local / "extracted" / f"{game_id}_payload.bin"
        for source, dest in outputs:
            dest.parent.mkdir(parents=True, exist_ok=True)
            source.replace(dest)
        # Leave the timestamp alone when the translated program has not changed.
        if not target.is_file() or target.read_bytes() != payload:
            staged = Path(temp) / target.name
            staged.write_bytes(payload)
            target.parent.mkdir(exist_ok=True)
            staged.replace(target)
        print(f"\n{target}: {len(payload):,} bytes, sha256 {hashlib.sha256(payload).hexdigest()}")
        print(f"  load_address = {binary['load_address']:#010x}  entry = {binary['entry']:#010x}")


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1],
                        help="project root (default: parent of tools/)")
    parser.add_argument("--roms", type=Path, help="chip directory or ZIP (default: local/rom/)")
    parser.add_argument("--list", action="store_true", help="verify and report without writing")
    parser.add_argument("--fs", action="store_true", help="show G1ROM directory records")
    parser.add_argument("--decrypted", action="store_true", help="also save local/decrypted/*.dec")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    roms = (args.roms or root / "local" / "rom").resolve()
    try:
        prepare(root, roms, inspect=args.list, fs=args.fs, decrypted=args.decrypted)
    except (OSError, ValueError, RuntimeError, zipfile.BadZipFile, zlib.error) as error:
        print(f"prepare: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
