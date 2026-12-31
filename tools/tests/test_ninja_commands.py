"""Offline Ninja draw commands from synthetic SDK, SQ and TA events."""

from io import BytesIO
from pathlib import Path
from struct import pack
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from match_draws import events
from ninja_commands import Commands, generate, sequence

QUEUE = 0xE0002000
HEADER = (0x828C000A, 1, 2, 3, 0, 0, 0, 0)
VERTICES = tuple((0xF0000000 if i == 2 else 0xE0000000,
                  i, 0x80000000, 0x7FC10001, 4, 5, 6, 0xCD) for i in range(3))
INPUT = tuple(x for v in VERTICES for x in (*v[1:7], 0))
TA = HEADER + sum(VERTICES, ())


def event(tag, *args):
    return pack(f"<{len(args) + 1}I", len(args) << 8 | tag, *args)


def render(words):
    return event(6, 7, 0, 0, 0, 0, *words)


def trace(*records):
    return BytesIO(b"AW3B0001" + b"".join(records) + event(13))


def direct(first, packets):
    return b"".join(event(14, first + i * 8, QUEUE + i * 32, *p)
                    for i, p in enumerate(packets))


def draw(fmt=0, data=INPUT):
    return event(1, 25, 5, 41, fmt, 3, 0x8C123000, 9, *data) + event(10, QUEUE, 4)


def command(header, vertices, group=0):
    return pack(f"<{10 + len(vertices)}I", *header[:4], 0, 0, 0, 0,
                group, len(vertices) // 7, *vertices)


class NinjaCommandTests(unittest.TestCase):
    def test_command_exists_before_any_vertex_burst_or_ta_submission(self):
        for fmt, raw in ((0, INPUT), (3, tuple(v + 1 if i % 7 < 3 else v
                                              for i, v in enumerate(INPUT)))):
            run = Commands(None, None, ())
            for tag, args in events(trace(draw(fmt, raw), event(2, 5), direct(0, (HEADER,)))):
                run.consume(tag, args)
            if fmt:
                self.assertFalse(run.writer.command)
                run.consume(16, (QUEUE, 3, 0, *INPUT))
            self.assertEqual(run.writer.command, command(HEADER, INPUT))
            self.assertEqual(run.writer.emitted, 1)
            self.assertEqual(run.serial, 0)

    def test_rejected_and_clipped_inputs_do_not_prepare_commands(self):
        for path in (1, 2):
            run = Commands(None, None, ())
            projected = INPUT if path == 1 else ()
            for tag, args in events(trace(draw(3), event(16, QUEUE, 3, path, *projected),
                                          direct(0, (HEADER,)), event(2, 4))):
                run.consume(tag, args)
            self.assertFalse(run.prepared)

    def test_only_one_well_formed_sequence_submission_can_be_selected(self):
        header = pack("<8sQIQI", b"AWSEQ001", 7, 1, 23, len(TA))
        data = header + bytes(0x2000) + pack("<32I", *TA)
        self.assertEqual(sequence(BytesIO(data)), (7, TA))
        for case in (b"", data[:-1], data[:16] + pack("<I", 2) + data[20:],
                     data[:28] + pack("<I", 0xffffffff) + data[32:]):
            with self.assertRaises(ValueError):
                sequence(BytesIO(case))

    def test_reversed_dma_emits_submit_order_and_header_groups(self):
        other = (HEADER[0], 11, 12, 13, *HEADER[4:])
        writes = bytearray()
        for base, header in ((0, HEADER), (128, other)):
            writes.extend(draw())
            for i, p in enumerate((header, *VERTICES)):
                writes.extend(event(3, base + 32 * i, QUEUE + 32 * i, *p))
            writes.extend(event(2, 1))
        words = other + TA[8:] + TA
        records = (writes, event(4, 0, 0x0C000080, 4), event(4, 32, 0x0C000000, 4),
                   render(words))
        report, payload = generate(trace(*records), 7, words, tuple(range(1, 9)))
        self.assertEqual(report["commands"], {"TextureEx": 2})
        self.assertEqual(payload, pack("<8sIII", b"AWCM0001", 7, 64, 2)
                         + command(other, INPUT, 1) + command(HEADER, INPUT, 5))
        with self.assertRaises(ValueError):
            generate(trace(*records), 7, words, (1,))

    def test_projection_and_packed_attributes_are_bit_exact(self):
        for fmt, flags in ((3, 10), (4, 14), (5, 2)):
            with self.subTest(fmt=fmt):
                header = (0x828C0000 | flags, *HEADER[1:])
                projected = tuple(x for v in VERTICES for x in
                                  (*v[1:4], *(v[4:6] if fmt != 5 else (0, 0)),
                                   v[6], v[7] if fmt == 4 else 0))
                raw = tuple(x + 1 if i % 7 < 3 else x for i, x in enumerate(projected))
                words = header + TA[8:]
                stream = trace(draw(fmt, raw), event(16, QUEUE, 3, 0, *projected),
                               direct(0, (header, *VERTICES)), event(2, 1), render(words))
                _, payload = generate(stream, 7, words)
                self.assertEqual(payload, pack("<8sIII", b"AWCM0001", 7, 32, 1)
                                 + command(header, projected))

    def test_segmented_draw_reuses_header_across_vblank(self):
        begin = event(1, 2, 4, 41, 0, 9) + event(10, QUEUE, 1)
        strip = event(1, 25, 5, 41, 0, 3, 0x8C123000, 9, *INPUT) + event(10, QUEUE, 3)
        words = TA + TA[8:]
        stream = trace(begin, direct(0, (HEADER,)), event(2, 1),
                       strip, direct(8, VERTICES), event(2, 1), event(9, 6),
                       strip, direct(32, VERTICES), event(2, 1),
                       event(1, 3, 6, 41), event(2, 1), render(words))
        _, payload = generate(stream, 7, words)
        self.assertEqual(payload, pack("<8sIII", b"AWCM0001", 7, 56, 2)
                         + command(HEADER, INPUT) * 2)

    def test_verified_clipped_header_has_zero_commands(self):
        end = (0, *HEADER[1:])
        stream = trace(draw(3), event(2, 4), event(16, QUEUE, 3, 1, *INPUT),
                       direct(0, (HEADER, end)), render(HEADER + end))
        report, payload = generate(stream, 7, HEADER + end)
        self.assertEqual(report["empty_clip_headers"], 1)
        self.assertEqual(payload, pack("<8sIII", b"AWCM0001", 7, 16, 0))

    def test_clipped_output_prepares_distinct_strips_before_any_vertex_write(self):
        for fmt, flags in ((3, 10), (4, 14), (5, 2)):
            with self.subTest(fmt=fmt):
                header = (0x828C0000 | flags, *HEADER[1:])

                def snapshot(v):
                    return (*v[1:4], *(v[4:6] if fmt != 5 else (0, 0)),
                            v[6], v[7] if fmt == 4 else 0)

                src = sum(map(snapshot, VERTICES), ())
                edge = (0xe0000000, 22, 23, 24, 25, 26, 0xff112233, 0x80445566)
                packets = (edge, *VERTICES, *VERTICES)
                clipped = tuple(x for v in packets for x in (v[0], *snapshot(v)))
                original = src + src[:7]
                start = (event(1, 25, 5, 41, fmt, 4, 0x8C123000, 9, *original),
                         event(10, QUEUE, 5), event(16, QUEUE, 4, 1, *original),
                         direct(0, (header,)), event(17, QUEUE, 7, *clipped))
                run = Commands(None, None, ())
                for tag, args in events(trace(*start)):
                    run.consume(tag, args)
                self.assertEqual(run.writer.clipped_commands,
                                 {1: command(header, snapshot(edge) + src), 5: command(header, src)})
                self.assertEqual(run.writer.emitted, 1)
                vertices = b"".join(event(14, i * 8, QUEUE + i * 32, *v)
                                    for i, v in enumerate(packets, 1))
                words = header + sum(packets, ())
                report, payload = generate(trace(*start, vertices, event(2, 1), render(words)),
                                           7, words, (13,) + (0,) * 7)
                self.assertEqual(sum(report["commands"].values()), 2)
                self.assertEqual(report["commands"], report["prepared"])
                self.assertEqual(payload, pack("<8sIII", b"AWCM0001", 7, 64, 2)
                                 + command(header, snapshot(edge) + src, 13)
                                 + command(header, src, 13))

    def test_explicit_empty_clip_requires_empty_ta_output(self):
        start = (draw(3), event(16, QUEUE, 3, 1, *INPUT), direct(0, (HEADER,)),
                 event(17, QUEUE, 0), event(2, 1))
        words = HEADER + (0,) * 8
        report, payload = generate(trace(*start, render(words)), 7, words)
        self.assertEqual(report["empty_clip_headers"], 1)
        self.assertFalse(report["prepared"])
        self.assertEqual(payload, pack("<8sIII", b"AWCM0001", 7, 16, 0))
        with self.assertRaisesRegex(ValueError, "clip_topology"):
            generate(trace(*start, render(TA)), 7, TA)

    def test_export_requires_one_matching_render_and_a_linear_trace(self):
        complete = draw() + direct(0, (HEADER, *VERTICES)) + event(2, 1) + render(TA)
        self.assertIsNone(generate(trace(complete))[1])
        for data, frame, expected in ((complete, 8, TA), (complete * 2, 7, TA),
                                      (complete, 7, (*TA[:-1], 42)),
                                      (event(8, 0, 0, 0) + complete, 7, TA),
                                      (event(11, 0, 0) + complete, 7, TA)):
            with self.subTest(frame=frame, length=len(data)), self.assertRaises(ValueError):
                generate(trace(data), frame, expected)

    def test_refuse_unproven_or_unsupported_geometry(self):
        writes = direct(0, (HEADER, *VERTICES)) + event(2, 1)
        for label, source, words in (
                ("no writer", b"", TA),
                ("missing projection", draw(3) + writes, TA),
                ("clipped", draw(3) + event(16, QUEUE, 3, 1, *INPUT) + writes, TA),
                ("changed color", draw() + writes, (*TA[:-2], 50, TA[-1])),
                ("changed material", draw() + writes, (TA[0], 50, *TA[2:])),
                ("extra sprite", draw() + writes, TA + (0xA0000000,) + (0,) * 7
                 + (0xF0000000,) + (0,) * 15)):
            with self.subTest(label=label), self.assertRaises(ValueError):
                generate(trace(source, render(words)), 7, words)

    def test_user_clips_require_fallback_even_with_proven_geometry(self):
        for mode in (1, 2, 3):
            head = (HEADER[0] | (mode << 16), *HEADER[1:])
            words = head + TA[8:]
            data = trace(draw(), direct(0, (head, *VERTICES)), event(2, 1), render(words))
            with self.subTest(mode=mode), self.assertRaises(ValueError):
                generate(data, 7, words)


if __name__ == "__main__":
    unittest.main()
