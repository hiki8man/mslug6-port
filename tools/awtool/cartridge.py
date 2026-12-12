"""Shared cartridge metadata for project generation, preparation and CMake.

Keep this module independent of the NumPy-based offline cipher. Building the
framework or checking a manifest must work without a local cartridge dump.
"""
from contextlib import nullcontext
from pathlib import Path
import re
import tomllib
import zipfile
import zlib


_DEVICE = re.compile(r"CON|AUX|PRN|NUL|COM[1-9]|LPT[1-9]", re.I)


def validate_id(game_id: str) -> None:
    """The game ID is also used as a build target and filename stem."""
    if (not isinstance(game_id, str) or not re.fullmatch(r"[a-z][a-z0-9_]*", game_id)
            or _DEVICE.fullmatch(game_id)):
        raise ValueError("game.id must match [a-z][a-z0-9_]* and not be a Windows device name")


def _uint(table: dict, field: str, maximum: int = 0xFFFFFFFF) -> int:
    value = table.get(field)
    if type(value) is not int or not 0 <= value <= maximum:
        raise ValueError(f"{field} must be an integer in [0, {maximum:#x}]")
    return value


def load_cartridge(path: Path) -> dict:
    """Validate cartridge.toml before using its values as filenames or C++ data."""
    with Path(path).open("rb") as stream:
        cart = tomllib.load(stream)
    _uint(cart, "key", 0xFF)
    offset = _uint(cart, "payload_offset")
    size = _uint(cart, "payload_size")
    chips = cart.get("chips")
    if not isinstance(chips, list) or not chips:
        raise ValueError("cartridge.toml needs at least one [[chips]] entry (EPR first)")

    names = set()
    regions = []
    for chip in chips:
        if not isinstance(chip, dict):
            raise ValueError("each [[chips]] entry must be a table")
        name = chip.get("name")
        if (not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9_.-]*", name)
                or name.endswith(".")
                or _DEVICE.fullmatch(name.split(".")[0])):
            raise ValueError(f"invalid chip filename: {name!r}")
        if name.lower() in names:
            raise ValueError(f"duplicate chip name: {name}")
        names.add(name.lower())
        start = _uint(chip, "offset")
        length = _uint(chip, "size")
        _uint(chip, "crc32")
        end = start + length
        if not length or end > 0xFFFFFFFF or (start | length) & 1:
            raise ValueError(f"{name}: expected a nonempty word-aligned 32-bit cartridge range")
        for lo, hi in regions:
            if start < hi and end > lo:
                raise ValueError(f"{name}: overlapping chip ranges")
        regions.append((start, end))
    if chips[0]["offset"] != 0:
        raise ValueError("the first chip must be the EPR at offset zero")
    if offset < 0x70 or not size or (offset | size) & 1 or offset + size > chips[0]["size"]:
        raise ValueError("invalid payload range in the EPR")
    return cart


def verified_chips(roms: Path, cart: dict):
    """Yield (chip, raw bytes) in board order, using only manifest filenames for output."""
    names = {chip["name"].lower() for chip in cart["chips"]}
    sources = {}

    def match(name, item):
        key = name.lower()
        if key in names:
            if key in sources:
                raise ValueError(f"{roms}: ambiguous chip name {name}")
            sources[key] = item

    if roms.is_dir():
        archives = []
        for path in roms.iterdir():
            if path.is_file():
                match(path.name, path)
                if path.suffix.lower() == ".zip":
                    archives.append(path)
        if sources.keys() != names and archives:
            if len(archives) != 1:
                raise ValueError(f"{roms}: multiple ZIPs, specify one with --roms")
            roms = archives[0]
            sources.clear()

    with (zipfile.ZipFile(roms) if roms.is_file() else nullcontext()) as archive:
        if archive:
            for member in archive.infolist():
                if not member.is_dir():
                    # Member paths are never extracted. Use only their basename for lookup.
                    match(member.filename.replace("\\", "/").split("/")[-1], member)
        missing = names - sources.keys()
        if missing:
            raise ValueError(f"{roms}: missing chips: {', '.join(sorted(missing))}")
        for chip in cart["chips"]:
            name = chip["name"]
            item = sources[name.lower()]
            size = item.file_size if archive else item.stat().st_size
            if size != chip["size"]:
                raise ValueError(f"{name}: size {size} does not match {chip['size']}")
            with (archive.open(item) if archive else item.open("rb")) as stream:
                raw = stream.read(size + 1)
            if len(raw) != size or zlib.crc32(raw) != chip["crc32"]:
                raise ValueError(f"{name}: expected CRC32 {chip['crc32']:08x}")
            yield chip, raw


def read_header(epr: bytes) -> dict:
    """Decode boot metadata from the first 0x70 decrypted bytes of an AW EPR."""
    if len(epr) < 0x70 or not epr.startswith(b"SYSTEM_X_APP"):
        raise ValueError("invalid Atomiswave boot header (check the EPR and board key)")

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


def board_cipher(key: int):
    try:
        from awdec import AWCipher
    except ModuleNotFoundError as error:
        if error.name != "numpy":
            raise
        raise ValueError("cartridge preparation requires NumPy (python -m pip install numpy)") from error
    return AWCipher(key)


def checked_header(manifest: dict, epr: bytes) -> dict:
    header = read_header(epr)
    if (header["load_offset"] != manifest["payload_offset"]
            or header["program_size"] != manifest["payload_size"]):
        raise ValueError("boot program offset or size differs from cartridge.toml")
    return header


def inspect_header(manifest: dict, roms: Path) -> dict:
    """Verify the whole dump and inspect the EPR without creating local files."""
    try:
        for chip, raw in verified_chips(roms, manifest):
            if chip["offset"] == 0:
                cipher = board_cipher(manifest["key"])
                header = checked_header(manifest, cipher.decrypt_bytes(raw[:0x70]))
    except (RuntimeError, zipfile.BadZipFile, zlib.error) as error:
        raise ValueError(f"{roms}: cannot read cartridge: {error}") from error
    return header
