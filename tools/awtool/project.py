"""Build-time game profile. This module never reads the user's dump."""

from collections import Counter
import json
from pathlib import Path
import re
import tomllib

from awtool.cartridge import load_cartridge, validate_id


def _write(path: Path, contents: str):
    if not path.exists() or path.read_bytes() != contents.encode("utf-8"):
        path.write_text(contents, encoding="utf-8", newline="\n")


def _cpp(text: str) -> str:
    return json.dumps(text, ensure_ascii=False)


def configure(root: Path, out: Path):
    config = (root / "game/game.toml").read_text(encoding="utf-8")
    data = tomllib.loads(config)
    game = data["game"]
    cart = load_cartridge(root / "game/cartridge.toml")
    name = game["id"]
    validate_id(name)
    title = game["title"]
    exe = game["executable"]
    if not isinstance(title, str) or not title.strip() or not title.isprintable():
        raise ValueError("invalid game title")
    if not isinstance(exe, str) or not re.fullmatch(r"[A-Za-z0-9_-]+", exe):
        raise ValueError("invalid executable basename")
    if re.fullmatch(r"CON|AUX|PRN|NUL|COM[1-9]|LPT[1-9]", exe, re.I):
        raise ValueError("reserved Windows executable name")
    payload = f"{name}_payload.bin"
    if data["binary"]["path"] != f"../local/extracted/{payload}":
        raise ValueError(f"binary.path must point to ../local/extracted/{payload}")
    if data["atomiswave"]["cart"] != "../local/rom":
        raise ValueError("atomiswave.cart must point to ../local/rom")
    symbols = data.get("functions", {}).get("symbols", "")
    if symbols and not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9_.-]*", symbols):
        raise ValueError("functions.symbols must be a filename relative to game/")
    seen = Counter()
    units = []
    for relocation in data.get("relocations", []):
        dest = relocation["dest"]
        if type(dest) is not int or not 0 <= dest <= 0xffffffff:
            raise ValueError("invalid relocation destination")
        seen[dest] += 1
        suffix = f"_{seen[dest]}" if seen[dest] > 1 else ""
        units.append(f"{name}_reloc_{dest:08x}{suffix}")

    out.mkdir(parents=True, exist_ok=True)
    _write(out / "project.cmake", f"""set(AW_GAME_ID "{name}")
set(AW_GAME_EXE "{exe}")
set(AW_PAYLOAD_SIZE {cart['payload_size']})
set(AW_SYMBOLS "{symbols}")
set(AW_RELOC_UNITS "{';'.join(units)}")
""")
    package = dict(id=name, title=title, executable=exe)
    _write(out / "project.json", json.dumps(package, ensure_ascii=False, indent=2) + "\n")

    chips = cart["chips"]
    rows = "".join(
        '    {{"%s", 0x%08xu, 0x%08xu}, 0x%08xu},\n'
        % (chip["name"], chip["offset"], chip["size"], chip["crc32"])
        for chip in chips
    )
    literals = "\n".join("    " + _cpp(line) for line in config.splitlines(keepends=True))
    _write(out / "aw_project.h", f"""// Generated from game.toml and cartridge.toml. No dump data.
#pragma once
#include <array>
#include "boot/boot.h"
#include "rom/rom_setup.h"

namespace dream::project {{
inline constexpr std::array<rom::ChipSpec, {len(chips)}> kChips{{{{
{rows}}}}};
inline constexpr auto kLayout = [] {{
    std::array<aw::CartChip, kChips.size()> layout{{}};
    for (std::size_t i = 0; i < layout.size(); ++i) layout[i] = kChips[i];
    return layout;
}}();
inline constexpr rom::Cartridge kCartridge{{
    kChips, {cart['key']}u, {cart['payload_offset']}u, {cart['payload_size']}u, "{payload}"
}};
inline constexpr const char kConfig[] =
{literals};
inline constexpr boot::GameProfile kProfile{{
    .id = "{name}",
    .title = {_cpp(title)},
    .cart = kLayout,
    .patches = {{}},
    .cartridge = &kCartridge,
    .embedded_config = kConfig,
}};
}}  // namespace dream::project
""")
