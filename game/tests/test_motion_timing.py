"""Distinguish discrete sweeps and clocks from sustained movement."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import motion_timing as motion
import p2_60fps as p2


class MotionTimingTests(unittest.TestCase):
    def test_background_step_only_changes_both_single_precision_addends(self):
        marker = "    // 0x8c068762: fadd fr3,fr1\n"
        add = "c.fr[1] = fp::add(c.fr[1], c.fr[3]);"
        double = "set_dr(c, 0, fp::add(get_dr(c, 0), get_dr(c, 2)));"
        simple = marker + "    " + add + "\n"
        resume = marker + "    if (c.fpscr & FPSCR_PR) { " + double + " } else { " + add + " }\n"
        other = simple.replace("8c068762", "8c068764")
        out = p2._fixed_background_scroll(resume + simple + other, "test::")
        self.assertEqual(out.count("test::background_scroll_dx(m, c.fr[3])"), 2)
        self.assertIn(double, out)
        self.assertTrue(out.endswith(other))
        for invalid in (simple, resume, simple + simple + resume):
            with self.assertRaises(ValueError):
                p2._fixed_background_scroll(invalid, "test::")

    def test_only_self_destroying_contact_probe_has_fixed_reach(self):
        calls = ("fn_8c073ad6", "fn_8c0b1a20", "fn_8c05f278")
        ops = ["mov.l @(20,r3),r0", "tst #32,r0", "rts"]
        self.assertTrue(motion.fixed_probe(calls, ops))
        self.assertFalse(motion.fixed_probe(calls[:-1], ops))
        self.assertFalse(motion.fixed_probe(calls, ["bra 0x200"] + ops))
        self.assertFalse(motion.fixed_probe(calls, ops[1:]))

    def test_sprite_spin_requires_both_angle_and_rotation_output(self):
        ops = [
            "mov.l r4,@(8,r15)", "mov.l @r15,r2", "mov #34,r0", "mov.l @r15,r3",
            "mov #32,r1", "add r3,r1", "mov.w @r1,r3", "mov.w @(r0,r2),r1",
            "add r3,r1", "mov.w r1,@(r0,r2)", "mov.l @(8,r15),r2", "mov #92,r0",
            "mov.l @(r0,r2),r3", "mov.l @r15,r1", "mov #34,r0", "mov.w @(r0,r1),r2",
            "mov #-8,r1", "shad r1,r2", "mov #21,r0", "mov.b r2,@(r0,r3)",
        ]
        self.assertEqual(list(motion.sprite_spins(ops, "@r15")), [(8, 3, 8)])
        for index, replacement in [(4, "mov #30,r1"), (14, "mov #36,r0"), (18, "mov #20,r0")]:
            changed = ops.copy()
            changed[index] = replacement
            self.assertEqual(list(motion.sprite_spins(changed, "@r15")), [])

    def test_repeat_wait_must_reach_two_checks_of_same_word(self):
        pcs = list(range(32))
        ops = [""] * len(pcs)
        ops[4:6] = ["tst r1,r1", "bt 0xb"]
        ops[15:17] = ops[21:23] = ["tst r2,r2", "bf 0x1e"]
        loads = {3: (1, "w", 48, "", "r1"), 8: (6, "w", 48, "", "r2"),
                 14: (12, "w", 48, "", "r2"), 20: (18, "w", 48, "", "r2")}
        self.assertTrue(motion.shared_wait(ops, pcs, loads, 8))
        loads[20] = (18, "w", 50, "", "r2")
        self.assertFalse(motion.shared_wait(ops, pcs, loads, 8))
