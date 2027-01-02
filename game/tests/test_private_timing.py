"""Synthetic task-entry clocks, without any game data."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import private_timing


def wait_body(post=False, publish=False, name="named_callback"):
    ops = ["sts.l pr,@-r15", "add #-12,r15", "mov.l r4,@(8,r15)",
           "mov.l @(8,r15),r2", "mov.w 0x8c001020,r0", "mov.l @(r0,r2),r3",
           "mov.l r3,@(4,r15)", "mov.l @(4,r15),r2", "mov.w @(6,r2),r0",
           "add #-1,r0", "mov.w r0,@(6,r2)"]
    if post:
        ops += ["add #1,r0", "exts.w r0,r0", "cmp/pz r0", "bf 0x8c001040"]
    else:
        ops += ["exts.w r0,r0", "tst r0,r0", "bt 0x8c001040"]
    if publish:
        ops += ["mov.l @(8,r15),r4", "bsr 0x8c002000"]
    ops += ["add #12,r15", "lds.l @r15+,pr", "rts", "nop"]
    body = f"static void {name}__resume(Ctx& c) {{\n"
    for n, op in enumerate(ops):
        body += f"    // {0x8c001000 + 2*n:#x}: {op}\n"
        if n == 4:
            body += "    c.r[0] = static_cast<std::uint32_t>(176);\n"
    return body + "}\n"


class TaskWaitTest(unittest.TestCase):
    def test_post_decrement_keeps_expiry_on_clock_edge(self):
        updated = private_timing.apply(wait_body(post=True), "test::")
        self.assertIn("test::hold_private_clock(c.r[2] + 6u, 0x8c001012u)", updated)
        self.assertIn("c.t = true;", updated)
        self.assertIn("    }\n    // 0x8c00101c: bf ", updated)

    def test_publication_still_runs(self):
        updated = private_timing.apply(wait_body(publish=True, name="fn_8c001000"), "test::")
        self.assertIn("c.t = false;", updated)
        self.assertLess(updated.index("    }\n"), updated.index("bsr "))
        self.assertEqual(updated.count("hold_private_clock"), 1)

    def test_non_timers_are_untouched(self):
        src = wait_body()
        for lhs, rhs in [("176", "172"), ("mov.w r0,@(6,r2)", "mov.w r0,@(4,r2)"),
                         ("bt 0x8c001040", "bt 0x8c001000"), ("tst r0,r0", "cmp/pl r0"),
                         ("add #12,r15", "jsr @r5"), ("mov.l r4,", "mov.l r5,")]:
            variant = src.replace(lhs, rhs)
            self.assertEqual(private_timing.apply(variant, "test::"), variant)

    def test_phase_must_recheck_the_field_and_publish(self):
        body = wait_body().replace("0x8c001020", "#176")
        ops = [ins[2] for ins in private_timing._INS.finditer(body)][:11]
        ops += ["mov.l @(4,r15),r3", "mov.w @(6,r3),r0", "cmp/pl r0", "bt 0x24",
                "mov.l @(8,r15),r2", "mov.l 0xdeadbeef,r3", "mov.l r3,@(8,r2)",
                "mov.l @(8,r15),r4", "bsr 0x10", "rts"]
        pcs = [hex(2*i) for i in range(len(ops))]
        self.assertEqual(list(private_timing._phase_waits(ops, pcs)), [(9, "2", 6)])
        for i, op in [(12, "mov.w @(4,r3),r0"), (14, "bt 0x20"),
                      (17, "mov.l r3,@(4,r2)"), (19, "nop")]:
            variant = ops.copy()
            variant[i] = op
            self.assertFalse(list(private_timing._phase_waits(variant, pcs)))
