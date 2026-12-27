"""Shared cartridge metadata for project generation, preparation and CMake.

Keep this module independent of the NumPy-based offline cipher. Building the
framework or checking a manifest must work without a local cartridge dump.
"""
from __future__ import annotations

from contextlib import nullcontext
import hashlib
from pathlib import Path
import re
import sys
try:
    import tomllib
except ImportError:  # Python 3.8–3.10 on the developer machine
    import tomli as tomllib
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
    validate_cartridge(cart)
    return cart


def validate_cartridge(cart: dict, *, layout=False) -> None:
    """A board layout can omit measurements. A build manifest must include them."""
    _uint(cart, "key", 0xFF)
    if "boot" in cart:
        boot = cart["boot"]
        if not isinstance(boot, dict) or _uint(boot, "entry") & 1:
            raise ValueError("boot.entry must be an even 32-bit address")
        title = boot.get("title")
        if not isinstance(title, str) or not title.strip() or not title.isprintable():
            raise ValueError("invalid boot.title")
    chips = cart.get("chips")
    if not isinstance(chips, list) or not chips:
        raise ValueError("cartridge.toml needs at least one [[chips]] entry (EPR first)")

    region_size = _uint(cart, "region_size") if "region_size" in cart else 0
    if region_size & 1 or ("region_size" in cart and not region_size):
        raise ValueError("region_size must be a positive even size")
    if "fill" in cart and _uint(cart, "fill", 255) not in (0, 255):
        raise ValueError("fill must be 0 or 255")
    names = set()
    previous_end = 0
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
        # Even an unmeasured chip must occupy at least one word.
        length = 2 if layout and "size" not in chip else _uint(chip, "size")
        if not layout or "crc32" in chip:
            _uint(chip, "crc32")
        if "sha1" in chip and (not isinstance(chip["sha1"], str)
                               or not re.fullmatch("[0-9a-f]{40}", chip["sha1"])):
            raise ValueError(f"{name}: expected a lowercase SHA1 digest")
        mapped = _uint(chip, "mapped_size") if "mapped_size" in chip else length
        if "mapped_size" in chip and "size" not in chip:
            raise ValueError(f"{name}: mapped_size requires the original size")
        if not 0 < mapped <= length or mapped & 1:
            raise ValueError(f"{name}: invalid mapped_size or chip size")
        end = start + mapped
        if end > (region_size or 0xFFFFFFFF) or (start | length) & 1:
            raise ValueError(f"{name}: expected a word-aligned range inside the cartridge region")
        if start < previous_end:
            raise ValueError(f"{name}: unordered or overlapping chip ranges")
        previous_end = end
    if chips[0]["offset"] != 0:
        raise ValueError("the first chip must be the EPR at offset zero")
    if layout:
        for field in ("payload_offset", "payload_size"):
            if field in cart:
                _uint(cart, field)
        return
    offset = _uint(cart, "payload_offset")
    size = _uint(cart, "payload_size")
    visible = chips[0].get("mapped_size", chips[0]["size"])
    if offset < 0x70 or not size or (offset | size) & 1 or offset + size > visible:
        raise ValueError("invalid payload range in the EPR")


def file_crc32(path: Path) -> int:
    crc = 0
    with path.open("rb") as stream:
        while block := stream.read(1024 * 1024):
            crc = zlib.crc32(block, crc)
    return crc


def _match_renamed(chips, sources, extras):
    """Only a unique, unclaimed reference can supply a missing chip's address."""
    wanted = {}
    for chip in chips:
        name = chip["name"].lower()
        if name not in sources and "size" in chip and "crc32" in chip:
            wanted.setdefault((chip["size"], chip["crc32"]), []).append(name)
    if not wanted:
        return
    sizes = {size for size, _ in wanted}
    for item in extras:
        if isinstance(item, zipfile.ZipInfo):
            size, crc = item.file_size, item.CRC
        else:
            size = item.stat().st_size
            if size not in sizes:
                continue
            crc = file_crc32(item)
        matches = wanted.get((size, crc))
        if matches:
            if len(matches) != 1 or matches[0] in sources:
                raise ValueError(f"ambiguous size/CRC32 match for {', '.join(matches)}")
            sources[matches[0]] = item


def archive_index(archive: zipfile.ZipFile):
    """Keep actual members, since two revisions can have identical basenames."""
    index = {}
    for member in archive.infolist():
        if not member.is_dir():
            index.setdefault((member.file_size, member.CRC), []).append(member)
    return index


def read_indexed(chips, index, archive):
    for chip in chips:
        items = index.get((chip["size"], chip["crc32"]))
        if not items:
            raise ValueError(f"missing or mismatched chip: {chip['name']}")
        yield read_chip(chip, items.pop(), archive)


def read_chips(roms: Path, chips: list[dict] | None):
    """Read declared chips in board order, or a single unambiguous boot chip."""
    if not roms.is_dir() and not roms.is_file():
        raise ValueError(f"{roms}: expected a chip directory or ZIP file")
    names = {chip["name"].lower() for chip in chips} if chips else None
    sources = {}
    extras = []

    def match(name, item):
        key = name.lower()
        if names is None or key in names:
            if key in sources:
                raise ValueError(f"{roms}: ambiguous chip name {name}")
            sources[key] = item
        else:
            extras.append(item)

    if roms.is_dir():
        archives = []
        for path in roms.iterdir():
            if path.is_file():
                match(path.name, path)
                if path.suffix.lower() == ".zip":
                    archives.append(path)
        if names is not None and sources.keys() != names:
            _match_renamed(chips, sources, extras)
        if archives and ((names is None and len(sources) == 1) or
                         (names is not None and sources.keys() != names)):
            if len(archives) != 1:
                raise ValueError(f"{roms}: multiple ZIPs, specify one ZIP directly")
            roms = archives[0]
            sources.clear()
            extras.clear()

    with (zipfile.ZipFile(roms) if roms.is_file() else nullcontext()) as archive:
        if archive:
            # An adapter pinned to full fingerprints must also accept the merged
            # ZIP it was created from, independent of the current catalog.
            if chips and all({"size", "crc32", "sha1"} <= c.keys() for c in chips):
                yield from read_indexed(chips, archive_index(archive), archive)
                return
            for member in archive.infolist():
                if not member.is_dir():
                    # Member paths are never extracted. Use only their basename for lookup.
                    match(member.filename.replace("\\", "/").split("/")[-1], member)
            if names is not None and sources.keys() != names:
                _match_renamed(chips, sources, extras)
        if names is None:
            if len(sources) != 1:
                raise ValueError("specify --chip NAME=OFFSET for each chip or use --layout; "
                                 "the dump must contain exactly one chip for automatic mapping")
            item = next(iter(sources.values()))
            name = item.filename.replace("\\", "/").split("/")[-1] if archive else item.name
            chips = [{"name": name, "offset": 0}]
            names = {name.lower()}
        missing = names - sources.keys()
        if missing:
            raise ValueError(f"{roms}: missing chips: {', '.join(sorted(missing))}")
        for chip in chips:
            yield read_chip(chip, sources[chip["name"].lower()], archive)


def read_chip(chip, item, archive):
    """Verify the actual bytes, including any part hidden by a later chip."""
    name = chip["name"]
    size = item.file_size if archive else item.stat().st_size
    if "size" in chip and size != chip["size"]:
        raise ValueError(f"{name}: size {size} does not match {chip['size']}")
    if not size or size & 1 or size + chip["offset"] > 0xFFFFFFFF:
        raise ValueError(f"{name}: invalid chip size {size}")
    with (archive.open(item) if archive else item.open("rb")) as stream:
        raw = stream.read(size + 1)
    if len(raw) != size:
        raise ValueError(f"{name}: incomplete chip read")
    crc = zlib.crc32(raw)
    if "crc32" in chip and crc != chip["crc32"]:
        raise ValueError(f"{name}: expected CRC32 {chip['crc32']:08x}")
    # Python 3.8 lacks the usedforsecurity keyword. This is a catalog checksum.
    opts = {"usedforsecurity": False} if sys.version_info >= (3, 9) else {}
    if "sha1" in chip and hashlib.sha1(raw, **opts).hexdigest() != chip["sha1"]:
        raise ValueError(f"{name}: SHA1 mismatch")
    return dict(chip, size=size, crc32=crc), raw


def verified_chips(roms: Path, cart: dict):
    """Use the mandatory reference sizes and CRCs of a validated manifest."""
    return read_chips(roms, cart["chips"])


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
