"""Synthetic predicates and callback chains for the experimental task clock."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import random_timing as rt


class RandomTimingTests(unittest.TestCase):
    def test_pair_only_a_masked_animation_speed_write(self):
        ops = ["mov.l @(12,r15),r2", "mov #92,r0", "mov.l @(r0,r2),r3",
               "mov r3,r8", "add #18,r8", "mov.l 0x8c000040,r1", "jsr @r1",
               "and #127,r0", "add #64,r0", "mov.w r0,@r8"]
        self.assertEqual(rt._animation_sample(ops, 6), ("12", "8"))
        self.assertIsNone(rt._animation_sample(ops, -1))
        for i, op in [(1, "mov #88,r0"), (2, "mov.l @(r0,r4),r3"),
                      (4, "add #16,r8"), (7, "extu.b r0,r0"),
                      (8, "add r3,r0"), (9, "mov.w r0,@r9")]:
            self.assertIsNone(rt._animation_sample(ops[:i] + [op] + ops[i+1:], 6))

    def test_animation_initializers_and_multi_draws_run_normally(self):
        anim = {rt._PLAY, "wrap"}
        self.assertTrue(rt._refresh_site(("move", rt._DRAW, "wrap"), anim))
        for calls in [(rt._DRAW, rt._START), (rt._DRAW, rt._PLAY, "next"),
                      (rt._DRAW, rt._DRAW, rt._PLAY), (rt._PLAY,)]:
            self.assertFalse(rt._refresh_site(calls, anim))

    def test_idle_and_live_contact_have_distinct_owners(self):
        seq = {
            "idle": (*rt._POSE, "vm", "check", "fn_poll", "finish"),
            "entry": (rt._START, "fn_idle"),
            "linked": (*rt._POSE, "vm", "fn_poll", "contact", "finish"),
            "moving": (*rt._MOTION, "vm", "fn_poll", "contact", "finish"),
            "poll": (rt._DRAW,),
            "setup": (rt._DRAW, *rt._POSE, "vm", "finish"),
            "launch": (*rt._MOTION, "vm", "finish"),
        }
        edges = dict.fromkeys(("entry", "idle", "linked", "moving"), "setup")
        targets = {pc: [to] for pc, to in edges.items()}
        targets.update(entry=["idle"], setup=["launch"])
        def classify():
            return rt._ordered_states(seq, targets, {"setup"}, edges, {"vm"}, {"contact"})
        self.assertEqual(classify(), {"entry": ("Idle", "idle"), "idle": ("Idle", "idle"),
                                      "linked": ("Contact", "linked"), "setup": ("Launch", "launch")})
        seq["poll"] = (rt._DRAW, "update")
        seq["launch"] = (*rt._POSE, "vm", "finish")
        self.assertFalse(classify())

    def test_alternating_transitions_require_return_path(self):
        seq = {"a": (rt._DRAW, rt._START, "fn_step1"), "b": (rt._DRAW, rt._START, "fn_step2"),
               "step1": (*rt._MOTION, "vm", "draw"), "step2": (*rt._MOTION, "vm", "draw")}
        targets = {"a": ["step1"], "b": ["step2"], "step1": ["b", "b"], "step2": ["a", "a"]}
        self.assertEqual(rt._alternating(seq, targets, {"vm"}), ["step1", "step2"])
        targets["step2"][0] = "exit"
        self.assertFalse(rt._alternating(seq, targets, {"vm"}))

    def test_predicate_requires_dynamic_unsigned_threshold_and_false_exit(self):
        head = ["jsr @r3", "extu.w r0,r0"]
        tail = ["bt 0x800", "mov #0,r0", "add #8,r15", "lds.l @r15+,pr", "rts"]
        for check in (["mov r0,r3", "mov.w @(2,r15),r0", "extu.w r0,r0", "cmp/ge r0,r3"],
                      ["mov.l @r15,r3", "mov #46,r2", "add r3,r2", "mov.b @r2,r2",
                       "extu.b r2,r2", "cmp/ge r2,r0"]):
            self.assertTrue(rt._poll(head + check + tail))
            self.assertFalse(rt._poll(head + check + ["bf 0x800"] + tail[1:]))
        self.assertFalse(rt._poll(head + ["mov #8,r2", "cmp/ge r2,r0"] + tail))
        self.assertFalse(rt._poll(head + ["and #31,r0"] + tail))

    def test_wait_only_on_separate_stationary_setup(self):
        tail = (*rt._POSE, "animate", "publish")
        for prefix in ((rt._DRAW,), (rt._SAMPLE, "fn_8c0b5034", rt._START)):
            self.assertTrue(rt._setup(prefix + tail, ["next"], {"animate"}))
            self.assertFalse(rt._setup(prefix + tail, ["x", "y"], {"animate"}))
            self.assertFalse(rt._setup(prefix + (*rt._MOTION, "animate", "publish"), ["x"], {"animate"}))
            self.assertFalse(rt._setup(prefix + tail[:-1] + (rt._CONTACT,), ["x"], {"animate"}))

    def test_duration_requires_both_recheck_and_callback_change(self):
        ops = ["mov.l r4,@(8,r15)", "mov.l @(8,r15),r2", "mov.w #176,r0",
               "mov.l @(r0,r2),r3", "mov.l r3,@(4,r15)", "mov.l @(4,r15),r2",
               "mov.w @(12,r2),r0", "add #-1,r0", "mov.w r0,@(12,r2)",
               "mov.l @(4,r15),r3", "mov.w @(12,r3),r0", "extu.w r0,r0",
               "cmp/pl r0", "bt 0x300", "mov.l r2,@(8,r3)", "rts"]
        pcs = [""] * 15 + ["0x300"]
        self.assertEqual(list(rt._duration(ops, pcs)), [(7, "2", "12")])
        for i, op in [(10, "mov.w @(8,r3),r0"), (14, "mov.l r2,@(12,r3)")]:
            self.assertFalse(list(rt._duration(ops[:i] + [op] + ops[i+1:], pcs)))
        self.assertFalse(list(rt._duration(["bf 0x300"] + ops, [""] + pcs)))
