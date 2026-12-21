"""Check the two loopback profiles without a board dump or a game binary."""
from pathlib import Path
import sys
import tempfile
import tomllib
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "framework/netplay/tests"))
from lan import source_profile, write_peer_profile


class TestLanProfile(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.game = self.root / "game"
        self.game.mkdir()
        self.manifest = ("key=1\npayload_offset=256\npayload_size=4\n"
                         "[[chips]]\nname='demo.bin'\noffset=0\nsize=260\ncrc32=0\n")

    def peers(self, source, manifest):
        (self.game / "game.toml").write_text(source, encoding="utf-8")
        (self.game / "cartridge.toml").write_text(manifest, encoding="utf-8")
        profile = source_profile(self.game)
        for guest in (False, True):
            work = self.root / "run" / ("guest" if guest else "host")
            work.mkdir(parents=True)
            board = write_peer_profile(work, profile, guest)
            local = tomllib.loads((work / "game.toml").read_text(encoding="utf-8"))
            self.assertEqual(board, work / ("guest_flash.bin" if guest else "aw_flash.bin"))
            self.assertEqual(work / local["atomiswave"]["flash"], board)
            self.assertNotIn("boot", local)
            for table, key in (("binary", "path"), ("atomiswave", "cart"), ("functions", "symbols")):
                if key in profile.get(table, {}):
                    self.assertEqual((work / local[table][key]).resolve(),
                                     (self.game / profile[table][key]).resolve())
            yield local
        self.assertEqual(profile, source_profile(self.game))

    def test_compact(self):
        manifest = self.manifest + "[boot]\ntitle='Demo'\nentry=0x8c010002\n"
        for peer in self.peers("[game]\nid='demo'\n", manifest):
            self.assertEqual(peer["game"], dict(id="demo", title="Demo", region="JP"))
            self.assertEqual(peer["binary"]["entry"], 0x8c010002)
            self.assertEqual(peer["binary"]["load_address"], 0x8c010002)

    def test_legacy_preserves_other_tables_and_absolute_paths(self):
        source = f"""
game.id='demo'
game.title='Demo'
binary.entry=0x8c010002
binary.load_address=0x8c010000
binary.path='{self.root.as_posix()}/local/extracted/demo_payload.bin'
atomiswave.cart='../local/rom'
atomiswave.flash='../local/nvram/aw_flash.bin'
functions.symbols='labels.txt'
[[relocations]]
source=32
size=8
dest=0x8c010004
overlay=true
[custom]
path='aw_flash.bin'
flash='原始'
"""
        expected = tomllib.loads(source)
        for peer in self.peers(source, self.manifest):
            for table in ("relocations", "custom"):
                self.assertEqual(peer[table], expected[table])
            self.assertEqual(peer["binary"]["path"], expected["binary"]["path"])
