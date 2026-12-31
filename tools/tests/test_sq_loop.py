"""Synthetic emitted blocks for the SH-4 word-copy post-pass."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from sq_loop import transform


HEADER = '#include "dream/runtime/sh4/sq_loop.h"\n'
HEAD = """L_00002100:
    // block 0x00002100 fp mode pr=? sz=0
"""
BODY = """    // 0x00002100: mov.l @r12+,r5
    c.r[5] = m.read32(c.r[12]); c.r[12] += 4;
    // 0x00002102: mov.l r5,@r8
    m.write32(c.r[8], c.r[5]);
    // 0x00002104: add #4,r8
    c.r[8] += static_cast<std::uint32_t>(4);
    // 0x00002106: add #-1,r15
    c.r[15] += static_cast<std::uint32_t>((-1));
    // 0x00002108: cmp/pl r15
    c.t = static_cast<std::int32_t>(c.r[15]) > 0;
    // 0x0000210a: bt 0x2100
    c.cycles += 6;
    if (c.t) { c.cycles += 1; if (c.cycles >= c.next_event) { c.pc = 0x00002100u; deliver_irq(c, m); } goto L_00002100; }
L_0000210c:
"""
BLOCK = HEAD + BODY
GUARD = "    if (::dream::sh4::try_sq_loop<12, 8, 5, 15>(c, m)) goto L_0000210c;\n"


class TestSqLoop(unittest.TestCase):
    def test_preserves_resume_label_scalar_path_and_exit(self):
        start = "    if (resume_pc == 0x2100u) goto L_00002100;\n"
        end = "    return;\n"
        expected = HEADER + start + HEAD + GUARD + BODY + end
        self.assertEqual(transform(start + BLOCK + end), (expected, 1))
        self.assertEqual(transform(expected), (expected, 0))

    def test_multiple_copies_share_one_include(self):
        high = BLOCK.replace("000021", "800021").replace("bt 0x2100", "bt 0x80002100")
        text, sites = transform(BLOCK + high)
        self.assertEqual(sites, 2)
        self.assertEqual(text.count(HEADER), 1)
        self.assertIn(GUARD.replace("0000210c", "8000210c"), text)

    def test_aliasing_and_invalid_registers_are_not_specialized(self):
        for new in ("5", "8", "12", "16"):
            with self.subTest(new=new):
                src = BLOCK.replace("15", new)
                self.assertEqual(transform(src), (src, 0))

    def test_unrecognized_timing_control_flow_and_side_effects_are_left_alone(self):
        for old, new in (
            ("cycles += 6", "cycles += 5"),
            ("cycles += 1", "cycles += 2"),
            ("c.cycles >= c.next_event", "c.cycles > c.next_event"),
            ("deliver_irq(c, m);", "dispatch_poll(c, m);"),
            ("c.pc = 0x00002100u", "c.pc = 0x00002102u"),
            ("goto L_00002100", "goto L_00002102"),
            ("L_0000210c:", "L_00002110:"),
            ("// 0x00002104", "L_00002104:\n    // 0x00002104"),
            ("m.write32(c.r[8]", "m.write32(c.r[5]"),
            ("m.read32", "m.read16"),
            ("c.r[12] += 4", "c.r[12] += 8"),
            ("c.t =", "observe(c);\n    c.t ="),
            ("    // block", "    if (m.observer) record();\n    // block"),
        ):
            with self.subTest(old=old):
                src = BLOCK.replace(old, new)
                self.assertNotEqual(src, BLOCK)
                self.assertEqual(transform(src), (src, 0))
