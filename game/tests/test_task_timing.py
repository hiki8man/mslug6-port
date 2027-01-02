"""Synthetic SH-4 shapes for the experimental 60 Hz task-clock pass."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import task_timing as timing


def clocks(body):
    slots = list(range(0, 2 * len(body), 2))
    ops = body + [""] * 12
    return list(timing._timer_sites(ops, slots, timing._loads(ops, "@r15"), "@r15"))


class TestTaskTiming(unittest.TestCase):
    def test_audio_jobs_gate_running_state_only(self):
        ops = ["sts.l pr,@-r15", "add #-8,r15", "mov.l r4,@(4,r15)", "mov.l @(4,r15),r2",
               "mov.w #176,r0", "mov.l @(r0,r2),r3", "mov.l r3,@r15",
               "mov.l @r15,r0", "mov.w @(6,r0),r0", "extu.w r0,r0",
               "cmp/eq #0,r0", "bt 0x1e", "cmp/eq #1,r0", "bt 0x24", "bra 0x36",
               "mov.l @r15,r3", "mov #1,r0", "mov.w r0,@(6,r3)",
               "mov.l @r15,r2", "mov.w @(8,r2),r0", "add #-1,r0", "mov.w r0,@(8,r2)",
               "exts.w r0,r0", "tst r0,r0", "bf 0x34", "jsr @r2", "nop", "rts"]
        def detect(body, calls):
            pcs = list(range(0, 2 * len(body), 2))
            code = body + [""] * 12
            return timing._sound_timer_branch(code, pcs, timing._loads(code, "@r15"), calls)

        calls = {"8c0d9c2c", "8c05f278"}
        self.assertEqual(detect(ops, calls | {"8c0d9ed4"}), 13)
        lifetime = [op.replace("@(8,r2)", "@(10,r2)") for op in ops]
        self.assertEqual(detect(lifetime, calls | {"8c11f40c"}), 13)
        self.assertIsNone(detect(ops, calls | {"8c05efbc"}))
        self.assertIsNone(detect(ops, {"8c05f278"}))
        self.assertIsNone(detect(ops[:20], calls))
        ops[21] = "mov.w r0,@(6,r2)"
        self.assertIsNone(detect(ops, calls))

    def test_continuous_hurt_box_after_wait(self):
        ops = ["bt 0x2", "mov.l @(4,r15),r4", "mov.l #0x8c0b2450,r3", "jsr @r3",
               "add #8,r15", "lds.l @r15+,pr", "rts"] + [""] * 12
        pcs = [0, 2, 4, 6, 10, 12, 14]
        self.assertTrue(timing._collision_poll(ops, pcs, 0))
        ops[3] = "jsr @r2"
        self.assertFalse(timing._collision_poll(ops, pcs, 0))
        ops[3] = "jsr @r3"
        ops[4] = "tst r0,r0"
        self.assertFalse(timing._collision_poll(ops, pcs, 0))
        ops[4] = "add #8,r15"
        ops[2] = "mov.l #0x8c0b1a20,r3"
        self.assertFalse(timing._collision_poll(ops, pcs, 0))

    def test_wait_not_ammo(self):
        read = ["mov.l @r15,r2", "mov #44,r0", "mov.b @(r0,r2),r3"]
        dec = read + ["add #-1,r3", "mov.b r3,@(r0,r2)"]
        end = ["mov #0,r0", "add #8,r15", "rts"]
        branch = read + ["cmp/pl r3", "bf 0x1e"]
        self.assertEqual(clocks(branch + dec + end), [("wait", 8, 4, True)])
        self.assertEqual(clocks(branch + ["jsr @r2"] + dec + end), [])
        self.assertEqual(clocks(branch + dec + ["bra 0x0"] + end), [])
        different = dec.copy()
        different[1] = "mov #45,r0"
        self.assertEqual(clocks(branch + different + end), [])

    def test_countdown_skips_trigger_and_decrement_together(self):
        read = ["mov.l @r15,r0", "mov #28,r2", "mov.w @(r0,r2),r3"]
        reset = ["mov.l @r15,r1", "mov #8,r3", "mov #28,r0", "mov.w r3,@(r0,r1)"]
        dec = read + ["add #-1,r3", "mov.w r3,@(r0,r2)"]
        ops = read + ["tst r3,r3", "bf 0x14"] + reset + ["bra 0x1e"] + dec + ["rts"]
        self.assertEqual(clocks(ops), [("reload", 13, 4, False)])
        ops[5] = "mov.l @(4,r15),r1"
        self.assertEqual(clocks(ops), [])

    def test_lifetime_with_forward_exit(self):
        read = ["mov.l @r15,r3", "mov.w @(2,r3),r0"]
        ops = read + ["add #-1,r0", "mov.w r0,@(2,r3)"] + read
        ops += ["cmp/pz r0", "bt 0x14", "jsr @r2", "rts", "mov r3,r4"]
        self.assertEqual(clocks(ops), [("lifetime", 2, 7, True)])
        ops[7] = "bt 0x2"
        self.assertEqual(clocks(ops), [])

    def test_one_shot_but_not_persistent_motion(self):
        ops = ["mov #0,r0", "mov.l #0x8c3fc138,r2", "mov.l @r2,r1",
               "shll16 r1", "mov.l r1,@(12,r3)", "mov.l #0x8c06d1fe,r1",
               "jsr @r1", "mov.l @r15,r2", "mov.w #136,r0", "mov.l @(r0,r2),r3",
               "mov #0,r2", "mov.l r2,@(12,r3)", "rts"]
        self.assertEqual(list(timing._script_distances(ops)), [(4, "3", 1, "1")])
        ops[11] = "mov.l r2,@(8,r3)"
        self.assertFalse(list(timing._script_distances(ops)))


if __name__ == "__main__":
    unittest.main()
