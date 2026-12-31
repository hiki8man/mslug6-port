"""Exercise single-game initialization using a synthetic boot header and no external packages."""
import json
from pathlib import Path
import struct
import sys
import tempfile
import tomllib
import unittest
from unittest.mock import patch
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from awtool.init import init_project
from awtool.project import configure, read_config


class TestInit(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.game = self.root / "game"
        self.cart = self.root / "layout.toml"
        self.entry = 0x8C010002
        epr = bytearray(260)
        epr[:12] = b"SYSTEM_X_APP"
        epr[0x30:0x34] = b"Demo"
        struct.pack_into("<III", epr, 0x60, 256, self.entry, 4)
        self.cart.write_text(f"""key = 1
payload_offset = 256
payload_size = 4
[[chips]]
name = "demo.bin"
offset = 0
size = {len(epr)}
crc32 = {zlib.crc32(epr)}
""")
        self.roms = self.root / "dump.zip"
        with zipfile.ZipFile(self.roms, "w") as archive:
            archive.writestr("folder/demo.bin", epr)
        cipher = self.enterContext(patch("awtool.cartridge.board_cipher"))
        cipher.return_value.decrypt_bytes.side_effect = lambda raw: raw

    def config(self):
        return tomllib.loads((self.game / "game.toml").read_text(encoding="utf-8"))

    def test_init_from_zip_separates_boot_and_load_addresses(self):
        init_project(self.root, "game_2", self.cart, self.roms, load_address=0x8C010000)
        self.assertEqual({f.name for f in self.game.iterdir()},
                         {"game.toml", "cartridge.toml", "game.h", "game.cpp", "main.cpp",
                          "CMakeLists.txt"})
        self.assertEqual((self.game / "cartridge.toml").read_bytes(), self.cart.read_bytes())
        self.assertFalse((self.root / "local").exists())
        cfg = self.config()
        self.assertEqual(cfg["game"], {"id": "game_2", "title": "Demo",
                                      "region": "JP", "executable": "game_2"})
        self.assertEqual(cfg["binary"], {"entry": self.entry, "load_address": 0x8C010000,
                                         "link_address": 0x8C010000,
                                         "path": "../local/extracted/game_2_payload.bin"})
        self.assertEqual(cfg["atomiswave"]["cart"], "../local/rom")
        self.assertEqual(cfg["atomiswave"]["flash"], "../local/nvram/aw_flash.bin")

    def test_empty_directory_and_explicit_entry_without_roms(self):
        self.game.mkdir()
        title = '試作 "ABC" \\ 2026'
        init_project(self.root, "demo", self.cart, entry=self.entry, title=title, region="USA")
        cfg = self.config()
        self.assertEqual(cfg["game"]["title"], title)
        self.assertEqual(cfg["game"]["region"], "USA")
        self.assertEqual(cfg["binary"]["load_address"], self.entry)

    def test_profile_needs_no_dump_and_uses_translator_relocation_names(self):
        title = '試作 "ABC" \\ 2026'
        init_project(self.root, "demo", self.cart, entry=self.entry, title=title)
        out = self.root / "build/game/profile"
        with (self.game / "game.toml").open("a", encoding="utf-8") as stream:
            for dest in (0x8C010004, 0x8C010080, 0x8C010004):
                stream.write(f"\n[[relocations]]\nsource = 0x8c010000\nsize = 4\ndest = {dest}\n")
        configure(self.root, out)
        package = json.loads((out / "project.json").read_text(encoding="utf-8"))
        self.assertEqual(package, dict(id="demo", executable="demo", title=title))
        cmake = (out / "project.cmake").read_text(encoding="utf-8")
        self.assertIn("demo_reloc_8c010004;demo_reloc_8c010080;demo_reloc_8c010004_2", cmake)
        header = (out / "aw_project.h").read_text(encoding="utf-8")
        self.assertIn(json.dumps(title, ensure_ascii=False), header)
        self.assertIn('kChips, 1u, 256u, 4u, "demo_payload.bin"', header)
        self.assertNotIn(str(self.root), header)
        self.assertFalse((self.root / "local").exists())
        mtimes = {f: f.stat().st_mtime_ns for f in out.iterdir()}
        configure(self.root, out)
        self.assertEqual(mtimes, {f: f.stat().st_mtime_ns for f in out.iterdir()})

    def test_profile_rejects_other_payload_or_package_paths(self):
        init_project(self.root, "demo", self.cart, entry=self.entry)
        path = self.game / "game.toml"
        original = path.read_text(encoding="utf-8")
        for before, after in (('executable = "demo"', 'executable = "../bad"'),
                              ("demo_payload.bin", "other_payload.bin"),
                              ("../local/rom", "../other/cart")):
            with self.subTest(key=before):
                path.write_text(original.replace(before, after), encoding="utf-8")
                with self.assertRaises(ValueError):
                    configure(self.root, self.root / "build")
        self.assertFalse((self.root / "build").exists())

    def test_render_profile_defaults_and_independent_overrides(self):
        init_project(self.root, "demo", self.cart, entry=self.entry)
        path = self.game / "game.toml"
        original = path.read_text(encoding="utf-8")
        out = self.root / "build"
        for submission in (None, "ta", "kamui", "ninja"):
            for batching in (None, "off", "strict", "atlas"):
                with self.subTest(submission=submission, batching=batching):
                    config = original
                    if submission or batching:
                        config += "\n[render]\n"
                    if submission:
                        config += f'submission = "{submission}"\n'
                    if batching:
                        config += f'batching = "{batching}"\n'
                    path.write_text(config, encoding="utf-8")
                    configure(self.root, out)
                    header = (out / "aw_project.h").read_text(encoding="utf-8")
                    cmake = (out / "project.cmake").read_text(encoding="utf-8")
                    source = "TA" if submission in (None, "ta") else submission.capitalize()
                    mode = (batching or "off").capitalize()
                    self.assertIn(f".render = {{render::Submission::{source}, "
                                  f"render::BatchMode::{mode}}}", header)
                    self.assertIn(f'set(AW_RENDER_SUBMISSION "{submission or "ta"}")', cmake)

    def test_render_profile_rejects_invalid_keys_types_and_modes(self):
        init_project(self.root, "demo", self.cart, entry=self.entry)
        path = self.game / "game.toml"
        original = path.read_text(encoding="utf-8")
        for key, value in (("render", '"ta"'), ("render.batch", '"strict"'),
                           ("render.batching", "true"), ("render.batching", '"auto"'),
                           ("render.submission", '["ta"]'), ("render.submission", '"fast"')):
            with self.subTest(key=key, value=value):
                path.write_text(f"{key} = {value}\n" + original, encoding="utf-8")
                with self.assertRaisesRegex(ValueError, key):
                    configure(self.root, self.root / "build")
        self.assertFalse((self.root / "build").exists())

    def test_render_section_preserves_embedded_slot_identity(self):
        init_project(self.root, "demo", self.cart, entry=self.entry)
        path = self.game / "game.toml"
        original = path.read_text(encoding="utf-8")
        fake = 'notes = """a literal header\n[render]\nbatching = "strict"\n"""\n\n'
        original = original.replace("[game]\n", "[game]\n" + fake)
        section = '[render] # host only\nsubmission = "ninja"\nbatching = "atlas"\n'
        for text in (original, section + "\n" + original, original + section,
                     original + "\n" + section + "\n\n",
                     original.replace("[binary]", section + "\n[binary]"),
                     original.replace("[functions]", section + "[functions]")):
            with self.subTest(text=text):
                path.write_text(text, encoding="utf-8")
                embedded, data = read_config(self.game, {})
                self.assertEqual(embedded, original)
                self.assertEqual(data["render"]["submission"], "ta" if text == original else "ninja")
                self.assertEqual(path.read_text(encoding="utf-8"), text)

    def test_reinitialization_cannot_replace_or_merge_game_files(self):
        init_project(self.root, "one", self.cart, entry=self.entry)
        before = {f.name: f.read_bytes() for f in self.game.iterdir()}
        with self.assertRaisesRegex(ValueError, "empty"):
            init_project(self.root, "two", self.cart, self.roms)
        self.assertEqual(before, {f.name: f.read_bytes() for f in self.game.iterdir()})

    def test_existing_unrelated_file_prevents_initialization(self):
        self.game.mkdir()
        marker = self.game / ".keep"
        marker.write_text("keep")
        with self.assertRaisesRegex(ValueError, "empty"):
            init_project(self.root, "demo", self.cart, self.roms)
        self.assertEqual(list(self.game.iterdir()), [marker])

    def test_bad_input_creates_no_game_directory(self):
        for options in ({}, {"entry": -1}, {"entry": True}, {"entry": 0x100000000},
                        {"entry": self.entry, "load_address": 1}, {"entry": 0, "region": ""},
                        {"roms": self.roms, "entry": 0x8C010000}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                init_project(self.root, "demo", self.cart, **options)
            self.assertFalse(self.game.exists())
        for game_id in ("", "../bad", "2nd", "a-b", "Foo", "nul", "lpt1"):
            with self.subTest(game_id=game_id), self.assertRaises(ValueError):
                init_project(self.root, game_id, self.cart, entry=self.entry)
            self.assertFalse(self.game.exists())
        self.cart.write_text("key = 1")
        with self.assertRaises(ValueError):
            init_project(self.root, "demo", self.cart, entry=self.entry)
        self.assertFalse(self.game.exists())


if __name__ == "__main__":
    unittest.main()
