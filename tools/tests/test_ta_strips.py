"""Synthetic TA FIFO packets, including misleading words in 64-byte payloads."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ta_strips import Strip, canonical, parse_strips


def packet(pcw):
    return (pcw,) + (0,) * 7


def run(count):
    return tuple(word for i in range(count)
                 for word in (0xF0000000 if i == count - 1 else 0xE0000000,
                              i, 0x80000000, 0x7FC12345, 4, 5, 6, 7))


class StripTests(unittest.TestCase):
    def test_ninja_words_preserve_order_and_bits_skip_stale_sq_data(self):
        for mode, kind, tail in ((2, "Polygon", (0, 0, 6, 0)),
                                 (10, "TextureEx", (4, 5, 6, 0)),
                                 (14, "TextureHEx", (4, 5, 6, 7))):
            with self.subTest(kind=kind):
                words = packet(0x828C0080 | mode) + run(3)
                strip, = parse_strips(words)
                self.assertEqual(strip, Strip(0, 8, 32, kind, 2, 3))
                self.assertEqual(canonical(words, strip), tuple(
                    w for i in range(3) for w in (i, 0x80000000, 0x7FC12345, *tail)))

    def test_one_header_multiple_strips_including_long_runs(self):
        words = packet(0x828C000A) + run(4) + run(8) + run(12) + packet(0)
        self.assertEqual(list(parse_strips(words)), [
            Strip(0, 8, 40, "TextureEx", 2, 4),
            Strip(0, 40, 104, "TextureEx", 2, 8),
            Strip(0, 104, 200, "TextureEx", 2, 12),
        ])

    def test_clip_and_object_list_set_are_not_vertices(self):
        clip, placement = packet(0x20000000), packet(0x40000000)
        words = (packet(0x80000002) + packet(0) + clip + packet(0x8400000E)
                 + placement + run(3)[:8] + clip + run(3)[8:] + placement + run(4))
        one, two = parse_strips(words)
        self.assertEqual(one, Strip(24, 40, 72, "TextureHEx", 4, 3))
        self.assertEqual(two, Strip(24, 80, 112, "TextureHEx", 4, 4))
        self.assertEqual(canonical(words, one), tuple(
            w for i in range(3) for w in (i, 0x80000000, 0x7FC12345, 4, 5, 6, 7)))

    def test_unsupported_polygons_keep_packet_alignment(self):
        # Flags, extra header chunk, extra chunk per vertex. Intensity-previous
        # (0x30) never supplies a face color, even with texture and offset.
        for flags, extra_h, extra_v in ((0x09, 0, 0), (0x10, 0, 0), (0x18, 0, 1),
                                        (0x28, 0, 0), (0x2C, 1, 0), (0x3C, 0, 0),
                                        (0x40, 0, 0), (0x48, 0, 1), (0x60, 1, 0),
                                        (0x68, 1, 1)):
            with self.subTest(flags=flags):
                header = packet(0x80000000 | flags) + packet(0xF0000000) * extra_h
                vertices = run(3)
                words = header
                for i in (0, 8, 16):
                    words += vertices[i:i + 8] + packet(0x80000002) * extra_v
                end = len(words)
                words += packet(0x80000002) + run(3)
                one, two = parse_strips(words)
                self.assertEqual(one, Strip(0, len(header), end, "Unsupported", 0, 3))
                self.assertEqual(two, Strip(end, end + 8, end + 32, "Polygon", 0, 3))
                with self.assertRaises(ValueError):
                    canonical(words, one)

    def test_sprite_and_modifier_are_independent_64_byte_primitives(self):
        for pcw in (0xA200002C, 0x8100002C, 0x8300002C):
            with self.subTest(pcw=pcw):
                primitive = packet(0xE0000000) + packet(0xF0000000)
                words = packet(pcw) + primitive * 2 + packet(0)
                self.assertEqual(list(parse_strips(words)), [
                    Strip(0, 8, 24, "Unsupported", (pcw >> 24) & 7, 1),
                    Strip(0, 24, 40, "Unsupported", (pcw >> 24) & 7, 1),
                ])

    def test_missing_end_marker_short_run_and_orphans_do_not_match(self):
        header = packet(0x80000002)
        missing_end = run(4)[:24]
        words = (header + missing_end + header + run(2) + run(3)
                 + missing_end + packet(0) + run(3))
        strips = list(parse_strips(words))
        self.assertEqual(strips, [
            Strip(0, 8, 32, "Incomplete", 0, 3),
            Strip(32, 40, 56, "Incomplete", 0, 2),
            Strip(32, 56, 80, "Polygon", 0, 3),
            Strip(32, 80, 104, "Incomplete", 0, 3),
            Strip(-1, 112, 136, "Incomplete", -1, 3),
        ])
        for strip in strips:
            if strip.kind == "Incomplete":
                with self.assertRaises(ValueError):
                    canonical(words, strip)

    def test_invalid_list_and_reserved_command_recover_at_next_header(self):
        header = packet(0x80000002)
        words = (packet(0x85000002) + run(3) + header + packet(0xC0000000) + run(3)
                 + header + run(3))
        self.assertEqual(list(parse_strips(words)), [
            Strip(0, 8, 32, "Unsupported", 5, 3),
            Strip(32, 48, 72, "Incomplete", 0, 3),
            Strip(72, 80, 104, "Polygon", 0, 3),
        ])

    def test_truncation_at_and_within_packet_boundaries(self):
        self.assertEqual(list(parse_strips(())), [])
        self.assertEqual(list(parse_strips(packet(0x81000002) + packet(0))), [])
        complete = packet(0x80000002) + run(4)
        strip, = parse_strips(complete)
        with self.assertRaises(ValueError):
            canonical(complete[:-1], strip)
        for words, first, count in (
            (packet(0x80000002)[:7], 7, 0),
            (packet(0x8000002C), 8, 0),
            (complete[:-8], 8, 3),
            (complete[:-1], 8, 3),
            (packet(0x80000018) + packet(0xF0000000), 8, 0),
        ):
            with self.subTest(pcw=words[0], size=len(words)):
                self.assertEqual(list(parse_strips(words)), [
                    Strip(0, first, len(words), "Incomplete", 0, count)])


if __name__ == "__main__":
    unittest.main()
