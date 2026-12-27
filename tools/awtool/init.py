"""Initialize one game per checkout without placing any chip data under game/."""
from __future__ import annotations

import json
from pathlib import Path

from .cartridge import inspect_header, load_cartridge, validate_id


_TEMPLATES = Path(__file__).resolve().parents[1] / "templates" / "game"


def _string(name: str, value: str) -> str:
    if not isinstance(value, str) or not value.strip() or not value.isprintable():
        raise ValueError(f"invalid game.{name}")
    # Escape quotes and backslashes in TOML basic strings, preserving UTF-8 titles.
    return json.dumps(value, ensure_ascii=False)


def empty_game(root: Path) -> Path:
    game = root.resolve() / "game"
    if game.resolve() != game or (game.exists() and (not game.is_dir() or any(game.iterdir()))):
        raise ValueError(f"{game}: expected an empty or missing game directory")
    return game


def write_adapter(game: Path, config: str, manifest: bytes) -> None:
    files = {name: (_TEMPLATES / name).read_bytes()
             for name in ("CMakeLists.txt", "game.h", "game.cpp", "main.cpp")}
    files["cartridge.toml"] = manifest
    files["game.toml"] = config.encode("utf-8")
    game.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        with (game / name).open("xb") as stream:
            stream.write(data)


def init_project(root: Path, game_id: str, cartridge: Path, roms: Path | None = None, *,
                 entry: int | None = None, load_address: int | None = None,
                 title: str | None = None, region: str = "JP") -> None:
    """Create a minimal game using a verified cartridge or a manual SH-4 entry point."""
    game = empty_game(root)
    validate_id(game_id)
    manifest = load_cartridge(cartridge)
    if "boot" in manifest:
        if entry is not None and entry != manifest["boot"]["entry"]:
            raise ValueError("--entry differs from cartridge.toml")
        entry = manifest["boot"]["entry"]
        if title is None:
            title = manifest["boot"]["title"]
    if roms is not None:
        header = inspect_header(manifest, roms)
        if entry is not None and entry != header["game_pc"]:
            raise ValueError("--entry differs from the boot header")
        entry = header["game_pc"]
        if title is None:
            title = header["title"] or game_id
    if entry is None:
        raise ValueError("supply --entry when initializing without --roms")
    if load_address is None:
        load_address = entry
    for name, address in (("entry", entry), ("load_address", load_address)):
        if type(address) is not int or not 0 <= address <= 0xFFFFFFFF or address & 1:
            raise ValueError(f"binary.{name} must be an even 32-bit address")

    # Resolve all inputs before creating game/. Never replace an existing file.
    config = (_TEMPLATES / "game.toml.in").read_text(encoding="utf-8").format(
        game_id=game_id, title=_string("title", game_id if title is None else title),
        region=_string("region", region), entry=entry, load_address=load_address,
    )
    write_adapter(game, config, cartridge.read_bytes())
