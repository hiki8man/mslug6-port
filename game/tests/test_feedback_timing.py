"""Synthetic feedback loops with non-game addresses and field offsets."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import feedback_timing as timing


def fixture():
    return ["mov.l r4,@(32,r15)", "mov.l @(32,r15),r2", "mov.w 0x8c000aaa,r0",
            "mov.l @(r0,r2),r3", "mov.l r3,@(20,r15)"]


def pc(i):
    return f"0x{0x8c001000 + i * 2:x}"


def emit(ops):
    lines = ["static void fn_8c001000__resume(Ctx& c, Memory& m) {"]
    for i, op in enumerate(ops):
        lines.append(f"    // {pc(i)}: {op}")
        if op == "mov.w 0x8c000aaa,r0":
            lines.append("    c.r[0] = static_cast<std::uint32_t>(176);")
        if op.startswith("mov.") and ",@" in op:
            lines.append("    m.write32(c.r[3], c.r[1]);")
        if op == "jsr @r2":
            lines += ["    c.cycles += 6;", f"    c.pc = {pc(i)}u; {timing._RNG}",
                      f"L_{pc(i+2)[2:]}:;"]
        if op == "jsr @r3":
            lines.append("    " + timing._POLAR)
    return "\n".join(lines + ["    " + timing._MOTION[0], "}", ""])


def spring():
    ops = fixture()
    ops += ["mov.l @(32,r15),r3", "mov.w #136,r0", "mov.l @(r0,r3),r2",
            "mov.l @(8,r2),r4", "mov.l @r15,r5", "sub r4,r5", "mov.l r5,@r15",
            "mov #-4,r6", "shad r6,r5", "mov.l @(20,r15),r7", "mov.l @(40,r7),r8",
            "add r8,r5", "add r5,r4", "mov.l r4,@(8,r2)", "mov.l @(44,r7),r9",
            "add r8,r9", "mov.l r9,@(44,r7)", "mov #0,r10", "mov.l @(44,r7),r9",
            "sub r9,r10", "shar r10", "shar r10", "sub r8,r10", "shar r10",
            "add r10,r8", "mov.l r8,@(40,r7)"]
    return emit(ops)


def steering():
    ops = fixture()
    ops += ["bt " + pc(len(ops)+8), "mov.l @(20,r15),r3", "shll8 r0", "extu.b r1,r1",
            "or r0,r1", "mov #10,r0", "mov.w r1,@(r0,r3)", "bra " + pc(len(ops)+14)]
    rand = ["mov.l #0x8c05bb30,r2", "jsr @r2"]
    ops += rand + ["mov #3,r1", "and r1,r0", "add #-2,r0", "mov.w r0,@(2,r15)"]

    def add_word(off):
        return ["mov.l @(20,r15),r3", f"mov #{off},r0", "add r0,r3", "mov.w @(2,r15),r0",
                "mov.w @r3,r2", "add r0,r2", "mov.w r2,@r3"]

    ops += add_word(10)
    ops += ["mov.l @(20,r15),r0", "mov #10,r1", "mov.w @(r0,r1),r0",
            "mov.l @(20,r15),r3", "mov.w @r3,r3", "sub r3,r0", "shar r0",
            "mov.l @(20,r15),r3", "mov #16,r0", "mov.w @(r0,r3),r3",
            "sub r3,r0", "shar r0", "shar r0", "mov.w r0,@(2,r15)"]
    ops += add_word(16)
    ops += ["mov.l @(20,r15),r3", "mov.l @(20,r15),r2", "mov #16,r0",
            "mov.w @(r0,r2),r2", "mov.w @r3,r0", "add r2,r0", "mov.w r0,@r3"]
    ops += rand + ["extu.w r0,r0", "mov #127,r1", "and r1,r0", "mov.l r0,@r15",
                   "mov.l @(32,r15),r3", "mov.w #160,r0", "mov.l @(r0,r3),r3",
                   "mov.l @r15,r1", "add r3,r1", "mov.l r1,@r15", "mov #123,r3",
                   "cmp/hs r3,r1", "bf " + pc(len(ops)+17), "mov #60,r3",
                   "mov.l r3,@r15", "mov.l @(32,r15),r2", "mov.l @r15,r3",
                   "mov.w #160,r0", "mov.l r3,@(r0,r2)", "mov.l @(20,r15),r5",
                   "mov.w @r5,r5", "extu.w r5,r5", "shlr8 r5", "mov.l @r15,r4",
                   "mov.l #0x8c0b5034,r3", "jsr @r3", "nop"]
    return emit(ops)


class FeedbackTests(unittest.TestCase):
    def test_groups_and_resume_points(self):
        for src, kind, count in ((spring(), 10, 3), (steering(), 11, 7)):
            out = timing.apply(src, "lab::")
            self.assertEqual(out.count(f"u, {kind}u, 0u, m.read32(m.read32(c.r[15] + 32u)"), count)
            self.assertEqual(out.count("lab::phys_inline_accel_allow"), count)
            self.assertEqual(out.count("else c.r[0] = 0u;"), src.count(timing._RNG))
            self.assertEqual(out.count("c.cycles +="), src.count("c.cycles +="))
            self.assertEqual(out.count("L_8c"), src.count("L_8c"))
            self.assertTrue(out.endswith("    " + timing._MOTION[0] + "\n}\n"))
            self.assertEqual(timing.apply(out, "lab::"), out)

    def test_partial_groups_never_intercepted(self):
        changes = [(spring(), ("(40,r7)", "shad r6", "sub r9,r10", "mov.w #136")),
                   (steering(), ("mov #10,r1", "mov #16,r0", "cmp/hs r3", "and r1", "c.pc = "))]
        for src, needles in changes:
            for needle in (*needles, timing._MOTION[0]):
                with self.subTest(needle=needle):
                    changed = src.replace(needle, "other", 1)
                    self.assertNotEqual(changed, src)
                    self.assertEqual(timing.apply(changed, "lab::"), changed)


if __name__ == "__main__":
    unittest.main()
