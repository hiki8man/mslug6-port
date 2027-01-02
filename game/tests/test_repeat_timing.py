"""Synthetic task bodies: only the field clock may run at half rate."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import repeat_timing as timing


def sites(body):
    ops = body + [""] * 16
    return list(timing._sites(ops, list(range(0, len(body)*2, 2)), "@r15"))


def translated(body, lines):
    src = "static void fn_8c000000__resume(Ctx& c, Memory& m) {\n"
    for i, op in enumerate(body):
        src += f"    // 0x{0x8c000000+2*i:x}: {op}\n    {lines.get(i, ';')}\n"
    return src + "}\n"


class TestRepeatTiming(unittest.TestCase):
    def test_delay_reloads_the_queue_armed_on_the_input_edge(self):
        ops = ["mov.b @(2,r0),r0", "mov.b r0,@(4,r2)", "mov.l @r15,r3",
               "mov #6,r2", "mov #21,r0", "mov.b r2,@(r0,r3)"] + ["nop"]*7
        ops += ["mov.l @r15,r3", "mov #21,r0", "mov.b @(r0,r3),r2", "add #-1,r2",
                "mov.b r2,@(r0,r3)", "exts.b r2,r2", "cmp/pz r2", "bt 0x40",
                "mov.l @r15,r2", "mov #0,r3", "mov #21,r0", "mov.b r3,@(r0,r2)",
                "mov.l @r15,r2", "mov.l @r15,r0", "mov.b @(2,r0),r0",
                "mov.b r0,@(4,r2)", "mov #1,r3", "nop", "nop", "nop", "rts"]
        self.assertEqual(sites(ops), [("burst", 15, 32, True)])
        ops[1] = "mov.b r0,@(3,r2)"
        self.assertFalse(sites(ops))

    def test_vulcan_lock_requires_both_aim_targets_and_the_stack_flag(self):
        body = ["mov.l r4,@(8,r15)", "mov.l @(8,r15),r2", "mov.w 0x8c000080,r0",
                "mov.l @(r0,r2),r3", "mov.l r3,@r15", "mov.b @(7,r0),r0",
                "mov.b r0,@(10,r2)", "mov.l @r15,r3", "mov #8,r2", "mov #29,r0",
                "mov.b r2,@(r0,r3)"] + ["nop"]*7 + ["mov.l @r15,r3", "mov #29,r0"]
        i = len(body)
        body += ["mov.b @(r0,r3),r2", "add #-1,r2", "mov.b r2,@(r0,r3)",
                 "exts.b r2,r2", "cmp/pz r2", f"bt {0x8c000000+2*(i+26):#x}",
                 "mov.l @r15,r2", "mov #0,r3", "mov #29,r0", "mov.b r3,@(r0,r2)",
                 "mov.l @r15,r2", "mov.l @r15,r0", "mov.b @(7,r0),r0",
                 "mov.b r0,@(10,r2)", "mov #1,r3", "mov #34,r0", "mov.w r3,@(r0,r15)",
                 "mov.l @r15,r2", "mov.l @r15,r0", "mov.w @(16,r0),r0",
                 "mov.w r0,@(22,r2)", "mov.l @r15,r3", "mov.w @(16,r3),r0",
                 "mov r15,r1", "add #38,r1", "mov.w r0,@r1", "rts"]
        lines = {2: "c.r[0] = static_cast<std::uint32_t>(176);", i+1: "c.r[2] -= 1;",
                 i+2: "m.write8(c.r[3] + c.r[0], c.r[2]);", i+4: "c.t = c.r[2] < 128;"}
        out = timing.apply(translated(body, lines), "lab::")
        self.assertEqual(out.count("lab::maintain_vulcan_lock"), 1)
        self.assertIn("c.t = true;\n    }\n    lab::maintain_vulcan_lock(c, m);", out)
        self.assertEqual(timing.apply(out, "lab::"), out)
        for j in (15, 20, 24):
            changed = body.copy()
            changed[i+j] = "nop"
            other = timing.apply(translated(changed, lines), "lab::")
            self.assertIn("lab::hold_private_clock", other)
            self.assertNotIn("maintain_vulcan_lock", other)

    def test_byte_phase_holds_both_wrapping_and_emission(self):
        body = ["mov.l r4,@(8,r15)", "mov.l @(8,r15),r2", "mov.w 0x8c000080,r0",
                "mov.l @(r0,r2),r3", "mov.l r3,@r15", "mov.l @r15,r0",
                "mov.b @(7,r0),r0", "mov.b r0,@(5,r15)", "mov.l @r15,r1",
                "mov.w 0x8c000084,r3", "mov.b @(7,r1),r0", "sub r3,r0",
                "mov.b r0,@(7,r1)", "bra 0x8c00001c", "mov.b @(5,r15),r0",
                "extu.b r0,r0", "cmp/ge r3,r0", "bt 0x8c000028",
                "mov.l @(8,r15),r4", "bsr 0x8c000100", "add #12,r15",
                "lds.l @r15+,pr", "rts"]
        lines = {2: "c.r[0] = static_cast<std::uint32_t>(176);",
                 9: "c.r[3] = static_cast<std::uint32_t>(96);",
                 11: "c.r[0] -= c.r[3];", 13: "// nop (delay slot)"}
        src = translated(body, lines)
        out = timing.apply(src, "lab::")
        self.assertIn("if (lab::hold_private_clock(c.r[1] + 7u, 0x8c000016u)) "
                      "c.r[3] = 0u;\n    c.r[0] -= c.r[3];", out)
        self.assertEqual(timing.apply(out, "lab::"), out)
        for invalid in ("cmp/ge r2,r0", "cmp/gt r3,r0", "cmp/eq r3,r0"):
            other = src.replace("cmp/ge r3,r0", invalid)
            self.assertEqual(timing.apply(other, "lab::"), other)
        self.assertEqual(timing.apply(src.replace("(96);", "(512);"), "lab::"),
                         src.replace("(96);", "(512);"))

    def test_signed_expiry_replaces_next_callback(self):
        body = ["mov.l r4,@(12,r15)", "mov.l @r15,r3", "mov.w @(6,r3),r0",
                "add #-1,r0", "mov.w r0,@(6,r3)", "exts.w r0,r0", "cmp/pz r0",
                "bt 0x16", "mov.l @(12,r15),r2", "mov.l 0x180,r1",
                "mov.l r1,@(8,r2)", "jsr @r3"]
        self.assertEqual(sites(body), [("lifetime", 2, 6, True)])
        self.assertFalse(sites(body + ["bf 0x2"]))
        body[10] = "mov.l r1,@(12,r2)"
        self.assertFalse(sites(body))

    def test_signed_zero_calls_only_the_task_finalizer(self):
        body = ["mov.l r4,@(4,r15)", "mov.l @(4,r15),r2", "mov.w 0x8c000080,r0",
                "mov.l @(r0,r2),r3", "mov.l r3,@r15", "mov.l @r15,r3",
                "mov.b @(6,r3),r0", "add #-1,r0", "mov.b r0,@(6,r3)",
                "exts.b r0,r0", "tst r0,r0", "bf 0x8c00001e", "mov.l @(4,r15),r4",
                "mov.l 0x8c000090,r2", "jsr @r2", "add #8,r15", "lds.l @r15+,pr", "rts"]
        src = translated(body, {2: "c.r[0] = static_cast<std::uint32_t>(176);",
                                7: "c.r[0] -= 1;", 8: "m.write8(c.r[3] + 6u, c.r[0]);",
                                10: "c.t = !c.r[0];", 11: "c.cycles += 8;", 14: "finish(c, m);"})
        out = timing.apply(src, "lab::")
        self.assertIn("if (!lab::hold_lifetime_clock(c.r[3] + 6u, 0x8c00000eu))", out)
        self.assertIn("c.t = false;\n    }\n    // 0x8c000016: bf", out)
        self.assertTrue(out.endswith(src[src.index("    c.cycles"):]))
        self.assertEqual(timing.apply(out, "lab::"), out)
        for old, new in [("mov.l @(4,r15),r4", "mov.l @r15,r4"),
                         ("jsr @r2", "jsr @r3"), ("add #8,r15", "nop"),
                         ("tst r0,r0", "tst r1,r1")]:
            other = src.replace(old, new)
            self.assertEqual(timing.apply(other, "lab::"), other)

    def test_zero_expiry_preserves_contact_and_reloads_the_held_field(self):
        body = ["mov.l r4,@(4,r15)", "mov.l @(4,r15),r2", "mov.w 0x8c000080,r0",
                "mov.l @(r0,r2),r3", "mov.l r3,@r15", "bt 0x8c000012",
                "mov.l @(4,r15),r2", "mov.l 0x8c000100,r1", "mov.l r1,@(8,r2)",
                "mov.l @r15,r2", "mov #22,r0", "mov.b @(r0,r2),r3", "tst r3,r3",
                "bt 0x8c000036", "mov.l @r15,r3", "mov #22,r0", "mov.b @(r0,r3),r2",
                "add #-1,r2", "mov.b r2,@(r0,r3)", "mov.l @r15,r1", "mov #22,r0",
                "mov.b @(r0,r1),r2", "tst r2,r2", "bf 0x8c000036", "mov.l @(4,r15),r1",
                "mov.l 0x8c000100,r3", "mov.l r3,@(8,r1)", "rts"]
        src = translated(body, {2: "c.r[0] = static_cast<std::uint32_t>(176);",
                                8: "contact(c, m);", 17: "c.r[2] -= 1;",
                                18: "m.write8(c.r[3] + c.r[0], c.r[2]);", 22: "c.t = !c.r[2];"})
        out = timing.apply(src, "lab::")
        self.assertIn("if (!lab::hold_lifetime_clock(c.r[3] + c.r[0], 0x8c000022u))", out)
        self.assertTrue(out.startswith(src[:src.index("    c.r[2] -= 1;")]))
        self.assertTrue(out.endswith("    }\n" + src[src.index("    // 0x8c000026"):]))
        self.assertEqual(timing.apply(out, "lab::"), out)
        for old, new in [("mov.l 0x8c000100,r1", "mov.l 0x8c000104,r1"),
                         ("bt 0x8c000036", "bt 0x8c000030"), ("tst r2,r2", "cmp/pl r2"),
                         ("mov.b @(r0,r1),r2", "mov.w @(r0,r1),r2"),
                         ("rts", "bra 0x8c000020")]:
            other = src.replace(old, new)
            self.assertEqual(timing.apply(other, "lab::"), other)

    def test_event_requires_reload_of_same_field(self):
        body = ["mov.l @r15,r2", "mov #36,r0", "mov.w @(r0,r2),r3",
                "add #-1,r3", "mov.w r3,@(r0,r2)", "extu.w r3,r3", "tst r3,r3",
                "bf 0x20", "mov.l @r15,r1", "mov #12,r3", "mov #36,r0",
                "mov.w r3,@(r0,r1)", "mov #0,r5", "mov.w 0x200,r4", "mov.l 0x204,r3",
                "jsr @r3", "mov.l @(4,r15),r4"]
        self.assertEqual(sites(body), [("repeat", 2, 6, False)])
        body[10] = "mov #38,r0"
        self.assertFalse(sites(body))

    def test_idle_and_active_share_clock_but_not_ammo(self):
        body = ["mov.l @r15,r3", "mov.b @(3,r3),r0", "tst r0,r0", "bt 0x10",
                "mov.l @r15,r2", "mov.b @(3,r2),r0", "add #-1,r0", "mov.b r0,@(3,r2)",
                "bra 0x3e", "mov.l @r15,r2", "mov #0,r0", "mov.b r0,@(1,r2)",
                "mov.l @r15,r3", "mov.b @(3,r3),r0", "add #-1,r0", "mov.b r0,@(3,r3)",
                "exts.b r0,r0", "cmp/pz r0", "bf 0x28", "bra 0x3e",
                "mov.l @r15,r2", "mov.b @(8,r2),r0", "add #-1,r0", "mov.b r0,@(8,r2)",
                "mov.l @r15,r1", "mov.l @r15,r2", "mov.b @(7,r2),r0", "mov r0,r2",
                "mov.b @(3,r1),r0", "add r2,r0", "mov.b r0,@(3,r1)", "rts"]
        self.assertEqual(sites(body), [("idle", 5, 12, None), ("active", 13, 12, True)])
        body[30] = "mov.b r0,@(4,r1)"
        self.assertFalse(sites(body))

    def test_generated_gate_keeps_cycles_and_call(self):
        body = ["mov.l r4,@(4,r15)", "mov.l @(4,r15),r2", "mov.w 0x8c000080,r0",
                "mov.l @(r0,r2),r3", "mov.l r3,@r15", "mov.l @r15,r2",
                "mov #36,r0", "mov.w @(r0,r2),r3", "add #-1,r3", "mov.w r3,@(r0,r2)",
                "extu.w r3,r3", "tst r3,r3", "bf 0x8c00002a", "mov.l @r15,r1",
                "mov #12,r3", "mov #36,r0", "mov.w r3,@(r0,r1)", "mov #0,r5",
                "mov.w 0x8c000100,r4", "mov.l 0x8c000104,r3", "jsr @r3", "rts"]
        lines = {2: "c.r[0] = static_cast<std::uint32_t>(176);",
                 8: "c.r[3] -= 1;", 9: "m.write16(c.r[2] + c.r[0], c.r[3]);",
                 11: "c.t = !c.r[3];", 12: "c.cycles += 18;", 20: "event(c, m);"}
        out = timing.apply(translated(body, lines), "lab::")
        self.assertIn("if (!lab::hold_private_clock(c.r[2] + c.r[0], 0x8c000010u))", out)
        self.assertIn("c.t = false;\n    }\n    // 0x8c000018: bf", out)
        self.assertEqual(out.count("    c.cycles += 18;"), 1)
        self.assertEqual(out.count("    event(c, m);"), 1)
        self.assertEqual(timing.apply(out, "lab::"), out)


if __name__ == "__main__":
    unittest.main()
