"""Build-time game profile. This module never reads the user's dump."""
from __future__ import annotations


from collections import Counter
import json
from pathlib import Path
import re
try:
    import tomllib
except ImportError:  # Python 3.8–3.10 on the developer machine
    import tomli as tomllib

from awtool.cartridge import load_cartridge, validate_id


_SUBMISSIONS = {"ta": "TA", "kamui": "Kamui", "ninja": "Ninja"}
_BATCHING = {"off": "Off", "strict": "Strict", "atlas": "Atlas"}


def _write(path: Path, contents: str):
    if not path.exists() or path.read_bytes() != contents.encode("utf-8"):
        path.write_bytes(contents.encode("utf-8"))


def _cpp(text: str) -> str:
    return json.dumps(text, ensure_ascii=False)


def boot_table(boot: dict) -> str:
    return f'[boot]\ntitle = {_cpp(boot["title"])}\nentry = {boot["entry"]:#010x}\n'


def _guest_config(text: str, data: dict) -> str:
    """Keep a standalone [render] table out of MemorySlot's bytewise config identity."""
    if "render" not in data:
        return text
    guest = {key: value for key, value in data.items() if key != "render"}
    lines = text.splitlines(keepends=True)
    for start, line in enumerate(lines):
        if not line.lstrip().startswith("["):
            continue
        try:
            if tomllib.loads(line) != {"render": {}}:
                continue
            end = start + 1
            while end < len(lines) and not lines[end].lstrip().startswith("["):
                end += 1
            # Keep the separator before the next table. For an appended section
            # remove the single blank line used to separate it from the old file.
            if end == len(lines) and start and not lines[start - 1].strip():
                start -= 1
            candidate = "".join(lines[:start] + lines[end:])
            # An apparent header can also be text inside a multiline string.
            if tomllib.loads(candidate) == guest:
                return candidate
        except tomllib.TOMLDecodeError:
            continue
    return text


def _check_boot_image(binary: dict, size: int) -> None:
    # Match framework/machine/machine.cpp: one contiguous 16 MiB RAM mirror, with the
    # entry pointing to a complete instruction in the loaded image.
    for field in ("entry", "load_address", "link_address"):
        addr = binary[field]
        if (addr & 0xDC000000) != 0x8C000000 and (addr & 0xFC000000) != 0x0C000000:
            raise ValueError(f"binary.{field} is outside SH-4 main RAM")
    load = binary["load_address"]
    if size > 0x1000000 - (load & 0xFFFFFF):
        raise ValueError("program does not fit in one RAM mirror at binary.load_address")
    offset = (binary["entry"] & 0x1FFFFFFF) - (load & 0x1FFFFFFF)
    if not 0 <= offset <= size - 2:
        raise ValueError("boot.entry is outside the program image, check binary.load_address")


def read_config(directory: Path, cart: dict) -> tuple[str, dict]:
    """Resolve the same AW defaults as the translator, without reading chip data."""
    text = (directory / "game.toml").read_text(encoding="utf-8")
    data = tomllib.loads(text)
    if "boot" in data:
        raise ValueError("[boot] belongs in cartridge.toml, not game.toml")
    if not isinstance(data.get("game"), dict):
        raise ValueError("game.toml requires a [game] table")
    text = _guest_config(text, data)
    render = data.setdefault("render", {})
    if not isinstance(render, dict):
        raise ValueError("game.toml: render must be a table")
    for key in render:
        if key not in ("submission", "batching"):
            raise ValueError(f"game.toml: unknown render.{key}")
    for key, choices, default in (("submission", _SUBMISSIONS, "ta"), ("batching", _BATCHING, "off")):
        value = render.setdefault(key, default)
        if not isinstance(value, str) or value not in choices:
            raise ValueError(f"game.toml: render.{key} must be one of {', '.join(choices)}")
    game = data["game"]
    name = game.get("id")
    validate_id(name)
    if "boot" in cart:
        boot = cart["boot"]
        # Preserve user tables, comments and discovery hints verbatim. Only the
        # header fields are needed to make the embedded profile self-contained.
        text += "\n" + boot_table(boot)
        game.setdefault("title", boot["title"])
        game.setdefault("region", "JP")
        for section in ("binary", "atomiswave"):
            if not isinstance(data.setdefault(section, {}), dict):
                raise ValueError(f"{section} must be a table")
        binary = data["binary"]
        if binary.setdefault("entry", boot["entry"]) != boot["entry"]:
            raise ValueError("binary.entry must match boot.entry")
        binary.setdefault("load_address", boot["entry"])
        binary.setdefault("path", f"../local/extracted/{name}_payload.bin")
        data["atomiswave"].setdefault("cart", "../local/rom")
        data["atomiswave"].setdefault("flash", "../local/nvram/aw_flash.bin")
    binary = data.get("binary")
    if not isinstance(binary, dict):
        raise ValueError("game.toml requires a [binary] table or a cartridge with [boot]")
    for field in ("entry", "load_address"):
        value = binary.get(field)
        if type(value) is not int or not 0 <= value <= 0xFFFFFFFF or value & 1:
            raise ValueError(f"game.toml: invalid binary.{field}")
    binary.setdefault("link_address", binary["load_address"])
    link = binary["link_address"]
    if (type(link) is not int or not 0 <= link <= 0xFFFFFFFF or
            (link ^ binary["load_address"]) & 0x1FFFFFFF):
        raise ValueError("binary.link_address must alias binary.load_address")
    if "boot" in cart:
        _check_boot_image(binary, cart["payload_size"])
    return text, data


def configure(root: Path, out: Path):
    cart = load_cartridge(root / "game/cartridge.toml")
    config, data = read_config(root / "game", cart)
    submission = data["render"]["submission"]
    batching = data["render"]["batching"]
    game = data["game"]
    name = game["id"]
    title = game["title"]
    exe = game.get("executable", name)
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
set(AW_RENDER_SUBMISSION "{submission}")
set(AW_PAYLOAD_SIZE {cart['payload_size']})
set(AW_SYMBOLS "{symbols}")
set(AW_RELOC_UNITS "{';'.join(units)}")
""")
    package = dict(id=name, title=title, executable=exe)
    _write(out / "project.json", json.dumps(package, ensure_ascii=False, indent=2) + "\n")

    chips = cart["chips"]
    rows = "".join(
        '    {{"%s", 0x%08xu, 0x%08xu, 0x%08xu}, 0x%08xu},\n'
        % (chip["name"], chip["offset"], chip["size"], chip.get("mapped_size", 0), chip["crc32"])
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
    kChips, {cart['key']}u, {cart['payload_offset']}u, {cart['payload_size']}u, "{payload}",
    {cart.get('region_size', 0)}u, {cart.get('fill', 0)}u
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
#ifdef DREAM_WITH_RENDERER
    .render = {{render::Submission::{_SUBMISSIONS[submission]}, render::BatchMode::{_BATCHING[batching]}}},
#endif
}};
}}  // namespace dream::project
""")
