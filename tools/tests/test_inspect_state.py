"""Synthetic AWSTATE v1 fixtures only."""
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import inspect_state as state


IDENTITY = 0x1254000000000123
FRAME = struct.pack("<4sIQ6I", b"VID1", 7, 2**32 + 9, 2, 1, 0, 0, 0, 0) + bytes(8)


def packed_slot(machine=b"opaque", video=FRAME, *, version=1, ident=IDENTITY,
                mpacked=None, vpacked=None, raw=None):
    m = zlib.compress(machine, 1) if mpacked is None else mpacked
    v = zlib.compress(video, 1) if vpacked is None else vpacked
    prefix = struct.pack("<8sIQ4I", b"AWSTATE\0", version, ident,
                         len(machine) if raw is None else raw, len(m), len(video), len(v))
    return prefix + struct.pack("<I", zlib.crc32(prefix + m + v)) + m + v


def checkpoint(events, ram_offset=None):
    # Current full-slot prefix. Fixed offsets intentionally independent of the reader.
    m = bytearray(35792068)
    struct.pack_into("<I", m, 0, 0x8c000002)
    if ram_offset is not None:
        m[300 + ram_offset] = 0x12
    m += struct.pack("<I", len(events))
    for name in events:
        m += struct.pack("<I", len(name)) + name + struct.pack("<Q", 33)
    m += struct.pack("<Q", 7) + bytes(12 + 32)
    m += struct.pack("<IB", 4, 1) * 3 + bytes(24 + 48 + 43)
    m += struct.pack("<Q", 27) + b"opaque"
    return m


class DiagnosticTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "slot1.state"

    def inspect(self, data, expected=None):
        self.path.write_bytes(data)
        inspected = state.inspect(self.path, expected)
        self.assertEqual(self.path.read_bytes(), data)
        self.assertEqual(list(self.path.parent.iterdir()), [self.path])
        return inspected

    def test_unknown_identity_does_not_select_a_layout(self):
        result = self.inspect(packed_slot())
        self.assertEqual(result.report["errors"], [])
        self.assertEqual(result.report["identity_check"], "not_requested")
        self.assertEqual(result.report["machine_layout"], "unexamined")
        self.assertEqual(result.report["preview"]["frame"], 2**32 + 9)
        self.assertFalse(result.sections)

    def test_identity_mismatch_still_checks_crc_but_never_decodes(self):
        data = packed_slot(mpacked=b"bad")
        mismatch = self.inspect(data, 0)
        self.assertEqual(mismatch.report["identity_check"], "mismatch")
        self.assertEqual(mismatch.report["errors"], [])
        self.assertFalse(mismatch.streams)
        damaged = self.inspect(data[:-1] + bytes([data[-1] ^ 1]), 0)
        self.assertEqual(damaged.report["identity_check"], "mismatch")
        self.assertIn("CRC32", damaged.report["errors"][0])
        self.assertIn("skipped", state.compare(mismatch, damaged))

    def test_invalid_container(self):
        good = packed_slot()
        for data, stage in ((good[:39], "truncated"), (b"Z" + good[1:], "magic"),
                            (packed_slot(version=2), "version"),
                            (good + b"x", "length mismatch"), (good[:-1], "length mismatch"),
                            (packed_slot(raw=0), "machine: invalid lengths"),
                            (packed_slot(raw=(64 << 20) + 1), "machine: invalid lengths"),
                            (packed_slot(mpacked=bytes(200)), "machine: invalid lengths"),
                            (packed_slot(video=b""), "video: invalid lengths")):
            with self.subTest(stage=stage):
                self.assertIn(stage, self.inspect(data).report["errors"][0])

    def test_strict_inflate(self):
        for data, stage in ((packed_slot(mpacked=b"bad"), "machine: zlib"),
                            (packed_slot(vpacked=b"bad"), "video: zlib"),
                            (packed_slot(raw=1), "decoded length"),
                            (packed_slot(raw=18), "decoded length"),
                            (packed_slot(vpacked=zlib.compress(FRAME)[:-1]), "incomplete"),
                            (packed_slot(vpacked=zlib.compress(FRAME) * 2), "trailing")):
            with self.subTest(stage=stage):
                self.assertIn(stage, self.inspect(data).report["errors"][0])

    def test_windows_miniz_bound(self):
        # At 40 MiB the first term wraps on Windows. The second term wins.
        raw = 40 << 20
        bound = 128 + raw + (raw // (31 * 1024) + 1) * 5
        state.validate_size("machine", raw, bound, 64 << 20)
        with self.assertRaises(state.InvalidState):
            state.validate_size("machine", raw, bound + 1, 64 << 20)

    def test_preview_constraints(self):
        blank = bytearray(FRAME[:40])
        blank[4] = 9
        self.assertFalse(state.preview(blank)["visible"])
        for index, value in ((0, 0), (4, 1), (4, 8), (4, 16), (16, 0), (20, 0),
                             (27, 1), (30, 1), (32, 4), (36, 8)):
            frame = bytearray(FRAME)
            frame[index] = value
            with self.subTest(index=index, value=value), self.assertRaises(state.InvalidState):
                state.preview(frame)
        with self.assertRaises(state.InvalidState):
            state.preview(FRAME[:-1])
        with self.assertRaises(state.InvalidState):
            state.preview(FRAME[:39])
        blank[4] |= 2
        with self.assertRaises(state.InvalidState):
            state.preview(blank)

    def test_machine_and_first_difference(self):
        events = [b"dma", b"dma", b"watchdog"]
        left = self.inspect(packed_slot(checkpoint(events)), IDENTITY)
        right = self.inspect(packed_slot(checkpoint(events[:2] + [b"rtc", b"watchdog"],
                                                     ram_offset=123)), IDENTITY)
        for item in (left, right):
            self.assertEqual(item.report["errors"], [])
            self.assertEqual(item.report["machine"]["spg"]["frames"], 27)
            self.assertEqual(item.report["machine"]["opaque_tail"]["size"], 6)
        self.assertFalse(left.report["machine"]["rtc_event"])
        self.assertTrue(right.report["machine"]["rtc_event"])
        diff = state.compare(left, right)
        self.assertEqual(diff["first_event_name"], 2)
        self.assertEqual(diff["first_byte"], {"machine": 423, "video": None})
        self.assertEqual(diff["first_ram_p1_address"], "8c00007b")
        self.assertEqual(state.first_difference(b"a", b"aa"), 1)
        self.assertEqual(state.first_difference(b"abc", b"abc"), None)

    def test_invalid_machine_stops_at_first_unsupported_field(self):
        m = checkpoint([b"rtc"])
        for pos, value, message in ((0, 1, "continuation"), (35792064, 64, "UTLB"),
                                    (35792068, 4097, "scheduler"), (35792072, 4097, "event"),
                                    (35792139, 5, "TMU")):
            with self.subTest(pos=pos):
                old = m[pos:pos+4]
                struct.pack_into("<I", m, pos, value)
                result = state.Inspection({}, {"machine": m})
                with self.assertRaisesRegex(state.InvalidState, message):
                    state.machine_prefix(result)
                m[pos:pos+4] = old
        bad = self.inspect(packed_slot(b"\x02\0\0\x8c"), IDENTITY)
        self.assertIn("truncated sh4", bad.report["errors"][0])
        self.assertEqual(bad.report["machine_layout"], "unknown_or_invalid")

    def test_command_status(self):
        self.path.write_bytes(packed_slot())
        for args, expected in (([], 0), (["--identity", "0000000000000000"], 2),
                               (["--identity", f"{IDENTITY:016x}"], 1)):
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(state.main([str(self.path), *args]), expected)
            self.assertEqual(json.loads(out.getvalue())["slots"][0]["file"], self.path.name)


if __name__ == "__main__":
    unittest.main()
