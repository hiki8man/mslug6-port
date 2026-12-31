"""Synthetic SDK -> SQ -> TA traces. No ROM, renderer or host floating-point math."""

import csv
from io import BytesIO, StringIO
from pathlib import Path
from struct import pack
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from match_draws import DrawMissLog, FIELDS, Matcher, events
from compare_draw_runs import compare

HEADER = (0x828C000A, 1, 2, 3, 0, 0, 0, 0)
VERTICES = tuple((0xF0000000 if i == 2 else 0xE0000000,
                  i, 0x80000000, 0x7FC10001, 4, 5, 6, 0xCD) for i in range(3))
INPUT = tuple(x for packet in VERTICES for x in (*packet[1:7], 0))
PACKETS = (HEADER, *VERTICES)
QUEUE = 0xE0002000
END_LIST = (0,) * 8
OBJECT = tuple(i + 1 if n % 7 < 3 else i for n, i in enumerate(INPUT))
CLIPPED = tuple(x for p in VERTICES for x in (*p[:7], 0))


def record(tag, *payload):
    return pack(f"<{1 + len(payload)}I", (len(payload) << 8) | tag, *payload)


class MatchTests(unittest.TestCase):
    def setUp(self):
        self.data = bytearray(b"AW3B0001")
        self.rows = []

    def emit(self, tag, *args):
        self.data.extend(record(tag, *args))

    def read(self, frame=None, request=None):
        def save(row):
            self.rows.append(dict(zip(FIELDS, row, strict=True)))

        return Matcher(save, frame, request).analyze(BytesIO(self.data + record(13)))

    def draw(self, offset=0, packets=PACKETS, direct=False, fallback=False, shift=0):
        self.emit(1, 25, 5, 41, 0, 3, 0x8C123000, 9, *INPUT)
        self.emit(10, QUEUE, len(packets))
        if fallback:
            self.emit(2, 5)
        for i, packet in enumerate(packets):
            self.emit(14 if direct else 3, offset + i * (8 if direct else 32),
                      QUEUE + shift + i * 32, *packet)
        if not fallback:
            self.emit(2, 1)

    def render(self, packets=PACKETS, base=0, source=0, frame=7):
        self.emit(6, frame, base, 0, base, source, *(w for p in packets for w in p))

    def begin_3d(self, fmt=3, vertices=OBJECT):
        self.emit(1, 30, 5, 42, fmt, 3, 0x8C123400, 1, *vertices)
        self.emit(10, QUEUE, 4)

    def test_three_3d_formats_use_projected_xyz_and_keep_raw_input(self):
        packets = []
        for fmt, bits in ((3, 10), (4, 14), (5, 2)):
            vertices = tuple(x for p in VERTICES for x in
                             (*p[1:4], *(p[4:6] if fmt != 5 else (0, 0)), p[6], p[7] if fmt == 4 else 0))
            original = tuple(x + 1 if i % 7 < 3 else x for i, x in enumerate(vertices))
            self.begin_3d(fmt, original)
            self.emit(16, QUEUE, 3, 0, *vertices)
            for i, packet in enumerate(((0x828C0000 | bits, *HEADER[1:]), *VERTICES)):
                self.emit(14, len(packets) * 8, QUEUE + i * 32, *packet)
                packets.append(packet)
            self.emit(2, 1)
        self.render(packets)
        result = self.read(request=1)
        self.assertEqual(result["request"]["vertices"], OBJECT)
        self.assertEqual(result["request"]["projected"], INPUT)
        self.assertEqual(result["paths"], {"native": 3})
        self.assertEqual([r["sdk_kind"] for r in self.rows],
                         ["Texture3DEx", "Texture3DHEx", "Polygon3DEx"])
        self.assertEqual([r["kind"] for r in self.rows], ["TextureEx", "TextureHEx", "Polygon"])
        for key, data in result["draws"].items():
            self.assertEqual(data["confirmed"], 1)
            self.assertEqual(result["projections"][key], {"normal": 1})

    def test_budget_fallback_with_projection_after_header_before_first_vertex(self):
        self.begin_3d()
        self.emit(2, 5)
        self.emit(3, 0, QUEUE, *HEADER)
        self.emit(16, QUEUE, 3, 0, *INPUT)
        for i, packet in enumerate(VERTICES, 1):
            self.emit(3, i * 32, QUEUE + i * 32, *packet)
        self.emit(4, 0, 0x0C000000, 4)
        self.emit(5, 64, 0, 32)
        self.render(source=1)
        result = self.read()
        self.assertEqual(result["reasons"], {"sq_dma": 1})
        self.assertEqual(result["outcomes"]["Texture3DEx"], {"budget": 1})
        self.assertEqual(self.rows[0]["projection"], "normal")

    def test_projected_snapshot_is_required_even_if_object_xyz_matches_ta(self):
        self.begin_3d(vertices=INPUT)
        for i, packet in enumerate(PACKETS):
            self.emit(14, i * 8, QUEUE + i * 32, *packet)
        self.emit(2, 1)
        self.render()
        self.assertEqual(self.read()["reasons"], {"missing_projection": 1})

    def test_different_projection_or_material_fails_even_with_a_matching_header(self):
        for lane in (0, 3, 5):
            self.begin_3d()
            projected = list(INPUT)
            projected[lane] += 1
            self.emit(16, QUEUE, 3, 0, *projected)
            for i, packet in enumerate(PACKETS):
                self.emit(14, i * 8, QUEUE + i * 32, *packet)
            self.emit(2, 1)
            self.render()
        self.assertEqual(self.read()["reasons"], {"vertex_mismatch": 1, "missing_header_or_snapshot": 2})

    def test_clipping_and_depth_rejection_do_not_inflate_confirmed_strip_count(self):
        self.begin_3d()
        self.emit(2, 2)
        self.emit(16, QUEUE, 3, 2)
        self.begin_3d()
        self.emit(2, 2)
        self.emit(16, QUEUE, 3, 1, *INPUT)
        self.emit(14, 0, QUEUE, *HEADER)
        self.begin_3d()
        self.emit(2, 2)
        self.emit(16, QUEUE, 3, 1, *INPUT)
        for i, packet in enumerate(PACKETS):
            self.emit(14, 8 + i * 8, QUEUE + i * 32, *packet)
        self.draw(40, direct=True)
        self.render((HEADER, *PACKETS, *PACKETS, END_LIST))
        result = self.read(request=2)
        self.assertEqual(+result["draws"]["Texture3DEx"],
                         {"rejected": 1, "header_only": 1, "clipped": 1})
        self.assertEqual(result["strips"]["TextureEx"], {"confirmed": 1, "clipped": 1})
        self.assertEqual(result["paths"], {"native": 1})
        self.assertEqual(result["request"]["status"], "header_only")
        self.assertIsNone(result["request"]["matches"][0]["strip"])
        self.assertEqual([r["strip"] for r in self.rows], [0, 1])

    def test_clipped_header_needs_its_actual_output_and_a_boundary(self):
        for packets in ((HEADER,), ((HEADER[0], 17, *HEADER[2:]), END_LIST)):
            self.begin_3d()
            self.emit(16, QUEUE, 3, 1, *INPUT)
            self.emit(14, 0, QUEUE, *HEADER)
            self.emit(2, 2)
            self.render(packets)
        self.assertEqual(self.read()["draws"]["Texture3DEx"], {"unmatched": 2})

    def test_clipped_last_header_can_share_its_cursor_with_list_terminator(self):
        # Only the control word is zeroed. The SQ still holds stale data.
        end = (0, *HEADER[1:])
        for direct in (True, False):
            self.begin_3d()
            self.emit(2, 4)
            self.emit(16, QUEUE, 3, 1, *INPUT)
            for i, packet in enumerate((HEADER, end)):
                self.emit(14 if direct else 3, i * (8 if direct else 32), QUEUE + i * 32, *packet)
            if not direct:
                self.emit(4, 0, 0x0C000000, 2)
            self.render((HEADER, end))
        result = self.read(request=2)
        self.assertEqual(+result["draws"]["Texture3DEx"], {"header_only": 2})
        self.assertEqual(result["request"]["matches"][0]["reason"], "clip_empty_eol")
        self.assertEqual(result["strips"], {})
        self.assertFalse(self.rows)

    def test_clipped_last_header_requires_the_same_consecutive_eol_burst(self):
        for fault in ("changed", "vertex", "header", "offset", "missing", "extra"):
            self.begin_3d()
            self.emit(2, 4)
            self.emit(16, QUEUE, 3, 1, *INPUT)
            self.emit(3, 0, QUEUE, *HEADER)
            packet = {"changed": (0, *HEADER[1:]), "vertex": VERTICES[0],
                      "header": HEADER}.get(fault, END_LIST)
            offset = 64 if fault == "offset" else 32
            self.emit(3, offset, QUEUE + 32, *packet)
            if fault == "extra":
                self.emit(3, 64, QUEUE + 64, *END_LIST)
            self.emit(4, 0, 0x0C000000, 1)
            if fault != "missing":
                self.emit(4, 8, 0x0C000000 + offset, 1)
            self.render((HEADER, HEADER if fault == "header" else END_LIST))
        self.assertEqual(self.read()["draws"]["Texture3DEx"], {"unmatched": 6})

    def test_invalid_projection_record_or_cursor_rejected(self):
        self.begin_3d()
        self.emit(2, 5)
        for args in [(QUEUE + 32, 3, 0, *INPUT), (QUEUE, 3, 0), (QUEUE, 3, 2, *INPUT),
                     (QUEUE, 3, 3), (QUEUE, 4, 2)]:
            with self.subTest(args=args[:3]), self.assertRaisesRegex(ValueError, "projection"):
                Matcher().analyze(BytesIO(self.data + record(16, *args) + record(13)))

    def test_clipped_draw_with_one_fewer_vertex_keeps_its_own_header(self):
        self.emit(1, 30, 5, 42, 3, 4, 0x8C123400, 1, *OBJECT, *OBJECT[:7])
        self.emit(10, QUEUE, 5)
        self.emit(2, 5)
        self.emit(3, 0, QUEUE, *HEADER)
        self.emit(16, QUEUE, 4, 1, *INPUT, *INPUT[:7])
        self.emit(17, QUEUE, 3, *CLIPPED)
        for i, packet in enumerate(VERTICES, 1):
            self.emit(3, i * 32, QUEUE + i * 32, *packet)
        self.emit(4, 0, 0x0C000000, 4)
        self.emit(5, 64, 0, 32)
        self.render(source=1)
        result = self.read(request=1)
        self.assertEqual(result["request"]["clip_output"], CLIPPED)
        self.assertEqual(result["clip_outputs"], dict(draws=1, vertices=3, strips=1, empty=0))
        self.assertEqual(result["reasons"], {"sq_dma": 1})
        self.assertEqual(self.rows[0]["route"], "whole")
        self.assertEqual(self.rows[0]["header_request"], 1)

    def test_clipped_proof_requires_all_strips_and_all_three_sources(self):
        for fault in ("sdk", "sq", "ta", "stale", "missing", "short"):
            self.emit(1, 30, 5, 42, 3, 4, 0x8C123400, 1, *OBJECT, *OBJECT[:7])
            self.emit(10, QUEUE, 5)
            self.emit(16, QUEUE, 4, 1, *INPUT, *INPUT[:7])
            self.emit(3, 0, QUEUE, *HEADER)
            tail = (*VERTICES[2][:6], 99, 0xCD)
            self.emit(17, QUEUE, 6, *CLIPPED, *CLIPPED[:-2], 99 if fault == "sdk" else 6, 0)
            for i, packet in enumerate(VERTICES * 2, 1):
                if i == 6:
                    if fault == "short":
                        break
                    if fault == "sq":
                        packet = tail
                self.emit(3, i * 32, QUEUE + i * 32, *packet)
            self.emit(2, 1)
            if fault == "stale":
                self.emit(15, 6 * 32)
            self.emit(4, 0, 0x0C000000, 7)
            self.render(PACKETS if fault == "missing" else
                        (*PACKETS, *VERTICES[:2], tail if fault == "ta" else VERTICES[2]))
        result = self.read()
        self.assertEqual(result["strips"]["TextureEx"], {"unmatched": 11})
        self.assertEqual(result["reasons"], {"vertex_mismatch": 4, "changed_packet": 2,
                                            "mixed_writers": 2, "short_write": 2, "clip_topology": 1})

    def test_clip_record_needs_queue_header_count_markers_and_canonical_attributes(self):
        self.begin_3d()
        self.emit(16, QUEUE, 3, 1, *INPUT)
        clipped = record(17, QUEUE, 3, *CLIPPED)
        header = record(14, 0, QUEUE, *HEADER)
        for bad in (clipped, header + clipped * 2,
                    header + record(17, QUEUE + 32, 3, *CLIPPED),
                    header + record(17, QUEUE, 2, *CLIPPED),
                    header + record(17, QUEUE, 6, *CLIPPED, *CLIPPED),
                    header + record(17, QUEUE, 3, *CLIPPED[:-1], 42),
                    header + record(17, QUEUE, 1, *CLIPPED[-8:]),
                    header + record(17, QUEUE, 3, *CLIPPED[:8] * 3),
                    header + record(14, 8, QUEUE + 32, *VERTICES[0]) + clipped):
            with self.subTest(length=len(bad)), self.assertRaisesRegex(ValueError, "clip"):
                Matcher().analyze(BytesIO(self.data + bad + record(2, 1) + record(13)))

    def test_repeated_identical_geometry_in_reversed_dma_order(self):
        self.draw(0)
        self.draw(128, fallback=True)
        self.emit(4, 0, 0x0D000080, 4)
        self.emit(4, 32, 0x0C000000, 4)
        self.render(PACKETS * 2)
        result = self.read()
        self.assertEqual(result["reasons"], {"sq_dma": 2})
        self.assertEqual([row["request"] for row in self.rows], [2, 1])
        self.assertEqual([row["outcome"] for row in self.rows], ["budget", "native"])

    def test_segmented_direct_reuses_one_header_across_vblank(self):
        self.emit(1, 1, 0, 41, 77)
        self.emit(2, 0)
        self.emit(1, 2, 4, 41, 0, 9)
        self.emit(10, QUEUE, 1)
        self.emit(14, 0, QUEUE, *HEADER)
        self.emit(2, 1)
        self.draw(8, VERTICES, direct=True)
        self.emit(9, 7)
        self.draw(32, VERTICES, direct=True)
        self.emit(1, 3, 6, 41)
        self.emit(2, 1)
        self.render(PACKETS + VERTICES)
        self.assertEqual(self.read()["reasons"], {"sq_direct": 2})
        self.assertEqual([row["header_request"] for row in self.rows], [2, 2])
        self.assertTrue(all(row["texture"] == 77 for row in self.rows))

    def test_saved_and_active_lists_have_independent_generations(self):
        self.draw(direct=True)
        self.emit(5, 64, 0, 32)
        self.draw(direct=True)
        self.render(base=64, frame=6)
        self.render(source=1)
        self.assertEqual(self.read(frame=7)["draws"]["TextureEx"]["confirmed"], 2)
        self.assertEqual(len(self.rows), 1)
        self.assertEqual(self.rows[0]["request"], 1)

    def test_equal_content_and_wrong_queues_never_prove_a_match(self):
        for n in (1, 2, 1):
            for _ in range(n):
                self.draw(shift=0x1000)
            self.emit(4, 0, 0x0C000000, 4)
            self.render()
        self.read()
        self.assertEqual([row["status"] for row in self.rows],
                         ["content_only", "ambiguous", "content_only"])

    def test_dma_cannot_reclaim_a_consumed_or_overwritten_burst(self):
        self.draw()
        self.emit(15, 64)
        self.emit(4, 0, 0x0C000000, 4)
        self.render()
        self.emit(4, 0, 0x0C000000, 4)
        self.render()
        self.assertEqual(self.read()["reasons"], {"mixed_writers": 1, "no_origin": 1})

    def test_header_and_active_lanes_must_match_but_sq_remnants_do_not_matter(self):
        self.draw(direct=True)
        self.render(((HEADER[0], 17, *HEADER[2:]), *VERTICES))
        self.draw(direct=True)
        self.render((*PACKETS[:-1], (*PACKETS[-1][:-1], 42)))
        self.draw(direct=True)
        self.render((*PACKETS[:-1], (*PACKETS[-1][:-2], 42, 0)))
        self.assertEqual(self.read()["reasons"],
                         {"changed_state": 1, "sq_direct": 1, "vertex_mismatch": 1})

    def test_same_texture_reuploaded_and_reselected_has_new_context(self):
        for i in range(2):
            for command in [(3, 41, 555, 0x4000, 128), (0, 41, 5), (1, 41, 4), (2, 41, 7, i)]:
                self.emit(1, 11, *command)
                self.emit(2, 0)
            self.draw(direct=True)
            self.render()
        info = self.read(request=10)["request"]
        self.assertEqual(info["states_at_draw"], {7: 1})
        self.assertEqual(info["vertices"], INPUT)
        self.assertEqual(info["matches"][0]["render"], 2)
        self.assertEqual([row["palette_revision"] for row in self.rows], [3, 8])
        self.assertEqual([row["upload_revision"] for row in self.rows], [1, 6])
        self.assertEqual([row["last_upload_destination"] for row in self.rows], [0x4000]*2)

    def test_restore_does_not_relabel_prediction_or_reuse_pending_packet(self):
        self.emit(11, 2, 1)
        self.draw(direct=True)
        self.emit(8, 0, 32, 6)
        self.emit(11, 2, 0)
        self.render()
        self.draw(direct=True)
        self.render()
        result = self.read()
        self.assertEqual(result["scope"], "all_executions")
        self.assertEqual(result["reasons"], {"missing_history": 1, "sq_direct": 1})
        self.assertEqual([row["request"] for row in self.rows], [0, 2])
        self.assertEqual(self.rows[1]["execution"], 2)

    def test_gap_invalidates_ownership(self):
        self.draw(direct=True)
        self.emit(12, 25)
        self.render()
        self.assertEqual(self.read()["reasons"], {"missing_history": 1})

    def miss_rows(self):
        misses = DrawMissLog()
        result = Matcher(miss_log=misses).analyze(BytesIO(self.data + record(13)))
        output = StringIO()
        misses.write(output, result["scope"])
        return list(csv.DictReader(StringIO(output.getvalue()), delimiter="\t"))

    def test_only_explicit_unregistered_sites_get_a_caller(self):
        self.emit(12, 25)  # old trace or exhausted request buffer
        for frame in (4, 15):
            self.emit(9, frame)
            self.emit(12, 22, 5, 0x8C123456)
            self.emit(10, QUEUE, 4)
            self.emit(16, QUEUE, 3, 0, *INPUT)  # no pending request after a gap
        self.emit(12, 22, 5, 0x8C123458)
        first, second = self.miss_rows()
        self.assertEqual(first["category"], "unregistered")
        self.assertEqual((first["site"], first["request"], first["caller_return"]),
                         ("22", "Draw", "0x8C123456"))
        self.assertEqual((first["hits"], first["first_vblank"], first["last_vblank"]),
                         ("2", "4", "15"))
        self.assertEqual(second["caller_return"], "0x8C123458")

    def test_missing_origin_and_sprite_are_independent_of_known_budget_fallback(self):
        self.draw(direct=True, fallback=True)
        self.render()
        self.render(frame=8)  # same vertices, no ownership
        sprite = (0xA2800000, *HEADER[1:])
        self.render((sprite, VERTICES[0], END_LIST), frame=9)
        a, b = self.miss_rows()
        self.assertEqual((a["category"], a["packet"], a["first_render"]),
                         ("no_origin", "TextureEx", "2"))
        self.assertEqual((b["category"], b["packet"], b["pcw"]),
                         ("unsupported", "Sprite", "0xA2800000"))
        self.assertFalse(a["site"] or b["site"] or a["caller_return"] or b["caller_return"])

    def test_unregistered_replay_is_labelled_and_does_not_reuse_an_old_vblank(self):
        self.emit(9, 55)
        self.emit(8, 0, 0, 0)
        self.emit(11, 10, 1)
        self.emit(12, 17, 0, 0x8C000020)
        row, = self.miss_rows()
        self.assertEqual(row["scope"], "all_executions")
        self.assertEqual(row["first_vblank"], "")
        self.emit(12, 17, 99, 0)
        with self.assertRaisesRegex(ValueError, "invalid unregistered"):
            self.miss_rows()

    def test_replay_discards_prediction_and_preview_but_preserves_submission_order(self):
        def step(frame, targets, mode=0):
            self.emit(11, frame, mode)
            for target in targets:
                self.emit(6, frame, 0, target, 0, 0)
            self.emit(9, frame)

        step(0, [])
        step(1, [1, 2])
        self.emit(8, 0, 0, 0)
        step(0, [])
        step(1, [8], mode=1)
        self.emit(8, 0, 0, 0)
        step(1, [9])
        self.emit(8, 0, 0, 0)
        prefix = self.data.copy()
        step(1, [1, 2])
        result = compare(BytesIO(self.data + record(13)), [2, 4], 2)
        self.assertEqual(result["discarded_steps"], 1)
        self.assertEqual(result["previews"], 1)
        self.assertEqual(result["confirmed_renders"], 2)
        self.data = prefix
        step(1, [2, 1])
        with self.assertRaisesRegex(ValueError, "differs"):
            compare(BytesIO(self.data + record(13)), [2, 4], 2)

    def test_replay_requires_an_explicit_restore_and_no_opaque_reuse(self):
        for mode in (0, 2):
            with self.subTest(mode=mode), self.assertRaises(ValueError):
                step = record(11, 0, 0) + record(9, 9)
                trace = self.data + step * 2 + record(11, 0, mode) + record(9, 9)
                compare(BytesIO(trace + record(13)), [1, 2], 1)

    def test_invalid_and_cut_short_records_are_rejected(self):
        for tail in (b"", record(2, 1)[:-2], record(3, 1), record(13) + b".", record(99)):
            with self.subTest(tail=tail), self.assertRaises(ValueError):
                list(events(BytesIO(self.data + tail)))
        self.emit(1, 25, 5, 41, 0, 3, 0, 0, *INPUT)
        with self.assertRaisesRegex(ValueError, "incomplete SDK call"):
            self.read()


if __name__ == "__main__":
    unittest.main()
