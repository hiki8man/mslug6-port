"""Distinguish discrete sweeps and clocks from sustained movement."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import motion_timing as motion


class MotionTimingTests(unittest.TestCase):
    def test_only_self_destroying_contact_probe_has_fixed_reach(self):
        calls = ("fn_8c073ad6", "fn_8c0b1a20", "fn_8c05f278")
        ops = ["mov.l @(20,r3),r0", "tst #32,r0", "rts"]
        self.assertTrue(motion.fixed_probe(calls, ops))
        self.assertFalse(motion.fixed_probe(calls[:-1], ops))
        self.assertFalse(motion.fixed_probe(calls, ["bra 0x200"] + ops))
        self.assertFalse(motion.fixed_probe(calls, ops[1:]))
