"""Synthetic dumps only. The test cipher passes bytes through and records board offsets."""
import contextlib
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from awtool.cartridge import inspect_header, load_cartridge, read_header
import prepare


class TestPrepare(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.game = self.root / "game"
        self.game.mkdir()
        self.manifest = self.game / "cartridge.toml"
        self.roms = self.root / "local/rom"
        self.payload = self.root / "local/extracted/demo_payload.bin"
        self.raw = self.root / "input"
        self.raw.mkdir()
        self.header = bytearray(256)
        self.header[:12] = b"SYSTEM_X_APP"
        struct.pack_into("<III", self.header, 0x60, 256, 0x8C010002, 4)
        self.epr = self.header + b"DATA"
        self.mpr = b"01234567"
        self.game_file = self.game / "game.toml"
        self.game_file.write_text('[game]\nid = "demo"\n[binary]\n'
                                  'load_address = 0x8C010000\nentry = 0x8C010002\n')
        self.spec = f"""key = 0x12
payload_offset = 256
payload_size = 4
[[chips]]
name = "chip-a"
offset = 0
size = {len(self.epr)}
crc32 = {zlib.crc32(self.epr)}
[[chips]]
name = "chip-b"
offset = 512
size = {len(self.mpr)}
crc32 = {zlib.crc32(self.mpr)}
"""
        self.manifest.write_text(self.spec)
        (self.raw / "chip-a").write_bytes(self.epr)
        (self.raw / "chip-b").write_bytes(self.mpr)
        self.calls = []

        def passthrough(data, base_word=0):
            self.calls.append(base_word)
            return data

        for module in ("prepare", "awtool.cartridge"):
            cipher = self.enterContext(patch(module + ".board_cipher"))
            cipher.return_value.decrypt_bytes.side_effect = passthrough
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        self.errors = self.enterContext(contextlib.redirect_stderr(io.StringIO()))

    def run_cli(self, *args):
        return prepare.main(["--root", str(self.root), *map(str, args)])

    def test_manifest_rejects_unsafe_or_ambiguous_chips(self):
        for old, new in [('chip-b', '../escape'), ('chip-b', 'NUL.dat'), ('chip-b', 'CHIP-A'),
                         ('offset = 512', 'offset = 252'), ('offset = 512', 'offset = 513'),
                         ('offset = 512', 'offset = 0xfffffffe'), ('0x12', 'true'),
                         ('0x12', '256'), ('payload_size = 4', 'payload_size = 6')]:
            with self.subTest(new=new):
                self.manifest.write_text(self.spec.replace(old, new))
                with self.assertRaises(ValueError):
                    load_cartridge(self.manifest)

    def test_header_inspection_needs_no_output(self):
        for invalid in (self.epr[:32], bytes(256)):
            with self.assertRaises(ValueError):
                read_header(invalid)
        cart = load_cartridge(self.manifest)
        self.assertEqual(inspect_header(cart, self.raw)["game_pc"], 0x8C010002)
        self.assertEqual(self.run_cli("--list", "--roms", self.raw), 0)
        self.assertFalse((self.root / "local").exists())

    def test_loose_chips_and_idempotent_rerun(self):
        self.assertEqual(self.run_cli("--roms", self.raw, "--decrypted"), 0)
        self.assertEqual(self.calls, [0, 256])
        self.assertEqual(self.payload.read_bytes(), b"DATA")
        self.assertEqual((self.roms / "chip-a").read_bytes(), self.epr)
        self.assertEqual((self.raw / "chip-a").read_bytes(), self.epr)
        self.assertEqual((self.root / "local/decrypted/chip-b.dec").read_bytes(), self.mpr)
        before = self.payload.stat().st_mtime_ns
        self.assertEqual(self.run_cli(), 0)
        self.assertEqual(before, self.payload.stat().st_mtime_ns)

    def test_zip_members_are_matched_by_basename(self):
        self.roms.mkdir(parents=True)
        path = self.roms / "dump.ZIP"
        with zipfile.ZipFile(path, "w") as z:
            z.writestr("cart/CHIP-A", self.epr)
            z.writestr("cart/chip-b", self.mpr)
            z.writestr("../extra", "ignored")
        self.assertEqual(self.run_cli(), 0)
        self.assertTrue(path.exists())
        self.assertFalse((self.root / "local/extra").exists())
        self.assertEqual(self.payload.read_bytes(), b"DATA")
        self.assertEqual((self.roms / "chip-b").read_bytes(), self.mpr)
        with zipfile.ZipFile(path, "a") as z:
            z.writestr("other/chip-a", self.epr)
        self.assertNotEqual(self.run_cli("--roms", path), 0)
        self.assertIn("ambiguous", self.errors.getvalue())

    def test_validation_never_replaces_an_existing_chip(self):
        self.roms.mkdir(parents=True)
        target = self.roms / "chip-b"
        target.write_bytes(b"original")
        self.assertNotEqual(self.run_cli("--roms", self.raw), 0)
        self.assertEqual(target.read_bytes(), b"original")
        self.assertFalse(self.payload.exists())
        self.assertFalse((self.roms / "chip-a").exists())

    def test_invalid_last_chip_does_not_publish_data(self):
        self.payload.parent.mkdir(parents=True)
        self.payload.write_bytes(b"previous")
        for data in (b"short", b"badcrc!!"):
            with self.subTest(data=data):
                (self.raw / "chip-b").write_bytes(data)
                self.assertNotEqual(self.run_cli("--roms", self.raw, "--decrypted"), 0)
                self.assertEqual(self.payload.read_bytes(), b"previous")
                self.assertFalse(self.roms.exists())
                self.assertFalse((self.root / "local/decrypted").exists())

    def test_header_and_game_must_agree(self):
        self.game_file.write_text(self.game_file.read_text().replace("0x8C010002", "0x8C010000"))
        self.assertNotEqual(self.run_cli("--roms", self.raw), 0)
        self.assertIn("entry", self.errors.getvalue())
        self.manifest.write_text(self.spec.replace("payload_size = 4", "payload_size = 2"))
        with self.assertRaisesRegex(ValueError, "offset or size"):
            inspect_header(load_cartridge(self.manifest), self.raw)


if __name__ == "__main__":
    unittest.main()
