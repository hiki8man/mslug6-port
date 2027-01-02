"""Synthetic ground-contact probes for the experimental 60 Hz solver."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import p2_60fps as timing


def load(pc, offset, src, dst):
    return (f"    // {pc:#x}: mov.l @({offset},r{src}),r{dst}\n"
            f"    c.r[{dst}] = m.read32(c.r[{src}] + {offset}u);\n")


class TestCompoundTiming(unittest.TestCase):
    def test_object_prediction_and_all_resumable_exits_are_paired(self):
        start = "    // 0x8c0b2d20: mov.l @(44,r15),r3\n"
        tail = "    // 0x8c0b3156: mov.l @(44,r15),r3\n"
        output = timing._object_sweeps(start + tail * 3, "p2::")
        self.assertEqual(output, "    p2::preview_object_sweep(m, c.r[15]);\n" + start
                         + ("    p2::finish_object_sweep(m, c.r[15]);\n" + tail) * 3)
        for src in (start, tail, start * 2 + tail, start + tail + tail.replace("44", "40")):
            with self.assertRaises(ValueError):
                timing._object_sweeps(src, "p2::")

    probes = (load(0x8C075A16, 8, 2, 3) + load(0x8C075A24, 12, 3, 3)
              + load(0x8C075FBA, 8, 2, 3) + load(0x8C075FC8, 12, 3, 3))
    move = load(0x8C0762B8, 8, 2, 1) + load(0x8C0762C2, 12, 2, 1)

    def test_only_motion_consumes_remainder(self):
        other = load(0x8C076628, 8, 2, 1)
        src = self.probes + self.move + other
        output = timing._compound_sweeps(src, "p2::")
        self.assertTrue(output.endswith(other))
        self.assertEqual(output.count("m.read32("), src.count("m.read32("))
        self.assertEqual(output.count("p2::compound_velocity("), 6)
        self.assertEqual(output.count(", false);"), 4)
        for axis, offset in enumerate((8, 12)):
            self.assertEqual(output.count(
                f"p2::compound_velocity(m, c.r[2], {axis}u, m.read32(c.r[2] + {offset}u), true);"), 1)

    def test_partial_or_duplicate_solver_rejected(self):
        for source in (self.probes, self.move, self.probes + self.move * 2):
            with self.assertRaises(ValueError):
                timing._compound_sweeps(source, "p2::")

    def test_vm_entry_and_wait_result_are_paired(self):
        entry = "    // 0x8c078f30: mov.l r8,@-r15\n"
        wait = "    // 0x8c079066: mov.l @(16,r15),r3\n"
        output = timing._motion_waits(entry + wait, "p2::")
        self.assertLess(output.index("before_motion_vm"), output.index(entry))
        self.assertLess(output.index("after_motion_wait"), output.index(wait))
        for source in (entry, wait, entry + wait * 2):
            with self.assertRaises(ValueError):
                timing._motion_waits(source, "p2::")
