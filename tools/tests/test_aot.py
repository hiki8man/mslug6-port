"""Prebuilt core packer tests with synthetic partitions. No translated game required."""
import ctypes
import hashlib
import os
from pathlib import Path
import re
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from aot import exports, pack

ZSTD = os.environ.get("AW_AOT_ZSTD_LIBRARY")


class TestCoffRelocations(unittest.TestCase):
    def test_extended_text_relocations_survive_packing(self):
        # Many call sites need just one distinct host binding. The overflow
        # marker counts itself and must never become a site in the manifest.
        count = 71061
        code = bytes(4 * count)
        relocs = pack.RELOC.pack(count + 1, 0, 0) + b"".join(
            pack.RELOC.pack(4 * n, 2, 20) for n in range(count))
        start = pack.HEADER.size + 2 * pack.SECTION.size
        ctor = start + len(code)
        table = ctor + 4
        init = table + len(relocs)
        symbols = init + pack.RELOC.size
        strings = b"register_functions\0__resume\0"
        data = b"".join([
            pack.HEADER.pack(0x14C, 2, 0, symbols, 3, 0, 0),
            pack.SECTION.pack(b".text", 0, 0, len(code), start, table, 0, 0xFFFF, 0, 0x61300020),
            pack.SECTION.pack(b".ctors", 0, 0, 4, ctor, init, 0, 1, 0, 0),
            code, bytes(4), relocs, pack.RELOC.pack(0, 0, 6),
            pack.SYMBOL.pack(b".text", 0, 1, 0, 3, 1), bytes(pack.SYMBOL.size),
            pack.SYMBOL.pack(b"external", 0, 0, 0, 2, 0),
            pack.WORD.pack(len(strings) + 4), strings,
        ])
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "demo_part_08.cpp.obj"
            path.write_bytes(data)
            obj, raw, _, size, sites, refs = pack.split_unit(path, 8, 32)
        self.assertEqual((size, sites, refs), (len(code), count, 1))
        self.assertEqual(raw[size:], bytes(8) + (pack.WORD.pack(4) + bytes(4)) * (count - 1))
        text = pack.SECTION.unpack_from(obj, pack.HEADER.size)
        self.assertEqual((text[5], text[7], text[9] & pack.IMAGE_SCN_LNK_NRELOC_OVFL), (0, 0, 0))

    def test_marker_is_only_present_with_overflow_flag(self):
        section = [0] * 10
        section[5], section[7] = 1, 0xFFFF
        data = bytes(1 + 0xFFFF * pack.RELOC.size)
        offsets = pack.relocation_range(data, section, len(data))
        self.assertEqual((offsets[0], len(offsets)), (1, 0xFFFF))

    def test_malformed_overflow_records_are_rejected(self):
        section = [0] * 10
        section[5], section[7], section[9] = 1, 0xFFFF, pack.IMAGE_SCN_LNK_NRELOC_OVFL
        for marker in [(0xFFFF, 0, 0), (71062, 1, 0), (71062, 0, 1)]:
            data = b"X" + pack.RELOC.pack(*marker)
            with self.subTest(marker=marker), self.assertRaisesRegex(ValueError, "overflow marker"):
                pack.relocation_range(data, section, len(data))
        data = b"X" + pack.RELOC.pack(71062, 0, 0) + bytes(71061 * pack.RELOC.size)
        for limit in (pack.RELOC.size, len(data) - 1):
            with self.subTest(limit=limit), self.assertRaises(ValueError):
                pack.relocation_range(data, section, limit)
        section[7] = 1
        with self.assertRaisesRegex(ValueError, "overflow header"):
            pack.relocation_range(data, section, len(data))


class TestExternalExports(unittest.TestCase):
    def test_host_supplies_cache_runtime_and_adapter_only(self):
        runtime = [
            ("_ZN5dream3sh410g_fn_cacheE", "B"),
            ("_ZN5dream3sh43rteEv", "T"),
            ("_ZN5dream4fenv7currentEv", "T"),
            ("_ZN5dream3gen8fn_dummyEv", "T"),
        ]
        adapter = [("_ZN4game5checkEv", "T"), ("_ZN4game5checkEv", "T"),
                   ("_ZN4game5stateE", "D"), ("_ZSt4swap", "T"), ("main", "T")]
        result = exports.exports(runtime, adapter)
        self.assertEqual(result.splitlines(), [
            "EXPORTS", "  _ZN4game5checkEv", "  _ZN5dream3sh410g_fn_cacheE DATA",
            "  _ZN5dream3sh43rteEv", "  _ZN5dream4fenv7currentEv"])
        self.assertEqual(result, exports.exports(reversed(runtime), reversed(adapter)))

    @patch("aot.exports.subprocess.check_output")
    def test_mingw_decoration_and_archive_headers(self, run):
        for x86, prefix in [(True, b"_"), (False, b"")]:
            run.return_value = (b"adapter.a[one.obj]:\n" + prefix + b"_ZN4game5checkEv T 1234 0\n"
                                + prefix + b"_ZN4game7missingEv U 0 0\n")
            self.assertEqual(list(exports.definitions("nm", ["adapter.a"], x86)),
                             [("_ZN4game5checkEv", "T")])


class TestAot(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.out = self.root / "game/aot"
        self.cache = self.out / "core.aot"
        self.parts = [Path("test_part_0.cpp.obj"), Path("test_reloc_abc.cpp.obj")]
        self.payloads = [b"one\0" * 64, b"second unit\0" * 128]

    def split(self, path, index, bits):
        self.assertEqual(path, self.parts[index])
        data = self.payloads[index]
        return b"link", data, "aw%05d" % index, len(data), 0, 0

    def build(self, bits, **kwargs):
        with patch.object(pack, "split_unit", self.split):
            pack.pack(self.out, self.parts, bits, **kwargs)
        blob = self.cache.read_bytes()
        header = (self.out / "aw_cache.inc").read_text(encoding="ascii")
        self.assertIn(f"sizeof(void*) * 8 == {bits}", header)
        self.assertIn(f"cache_size = {len(blob)};", header)
        digest = ", ".join(map(str, hashlib.sha256(blob).digest()))
        self.assertIn("expected[] = {" + digest + "};", header)
        sizes = [int(n) for n in re.findall(r", (\d+)\},", header)]
        self.assertEqual(len(sizes), 2)
        self.assertEqual(sum(sizes), len(blob))
        return [blob[:sizes[0]], blob[sizes[0]:]]

    @patch.object(pack, "ZstdEncoder", return_value=bytes)
    def test_resource_digest_matches_generated_manifest(self, _encoder):
        self.build(32)
        self.assertFalse((self.root / "game/data").exists())
        self.assertFalse((self.root / "game/core.aot").exists())
        expected = (self.out / "aw_cache.sha256").read_text(encoding="ascii")
        self.assertEqual(expected, hashlib.sha256(self.cache.read_bytes()).hexdigest())

    @patch.object(pack, "ZstdEncoder", return_value=bytes)
    def test_guest_address_partition_names(self, _encoder):
        for name in ("8c12", "11824", "23048"):
            with self.subTest(name=name):
                self.parts[0] = Path(f"test_part_{name}.cpp.obj")
                self.assertEqual(self.build(32), self.payloads)

    @patch.object(pack, "ZstdEncoder", return_value=bytes)
    def test_invalid_unit_keeps_previous_build(self, _encoder):
        self.build(32)
        (self.out / "unit0.obj").write_bytes(b"last good link")
        self.parts[1] = Path("unrelated.obj")
        before = {f: f.read_bytes() for f in self.root.rglob("*") if f.is_file()}
        with self.assertRaisesRegex(ValueError, "unexpected translation unit"):
            self.build(64)
        self.assertEqual(before, {f: f.read_bytes() for f in self.root.rglob("*") if f.is_file()})

    def test_invalid_target_bitness(self):
        with self.assertRaisesRegex(ValueError, "target bitness"):
            self.build(16)
        self.assertFalse(self.cache.exists())

    def test_missing_encoder_does_not_fall_back(self):
        with self.assertRaisesRegex(ValueError, "zstd-library"):
            self.build(64)
        self.assertFalse(self.cache.exists())

    @unittest.skipUnless(ZSTD, "set AW_AOT_ZSTD_LIBRARY to run native codec tests")
    def test_checksummed_zstd_frames(self):
        frames = self.build(64, zstd_library=ZSTD)
        self.assertEqual(frames, self.build(32, zstd_library=ZSTD))
        lib = ctypes.CDLL(str(Path(ZSTD).resolve()))
        size, ptr = ctypes.c_size_t, ctypes.c_void_p
        lib.ZSTD_decompress.argtypes = [ptr, size, ptr, size]
        lib.ZSTD_decompress.restype = size
        lib.ZSTD_isError.argtypes = [size]
        lib.ZSTD_isError.restype = ctypes.c_uint
        for frame, raw in zip(frames, self.payloads):
            self.assertEqual(frame[:4], bytes.fromhex("28 b5 2f fd"))
            self.assertTrue(frame[4] & 4)
            buf = ctypes.create_string_buffer(len(raw))
            self.assertEqual(lib.ZSTD_decompress(buf, len(raw), frame, len(frame)), len(raw))
            self.assertEqual(buf.raw, raw)
            bad = frame[:-1] + bytes([frame[-1] ^ 1])
            self.assertTrue(lib.ZSTD_isError(lib.ZSTD_decompress(buf, len(raw), bad, len(bad))))


if __name__ == "__main__":
    unittest.main()
