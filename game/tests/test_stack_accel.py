"""Synthetic SH-4 tests for direction-dependent constant acceleration."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import stack_accel as accel


def sample(horizontal):
    offset = 8 if horizontal else 12
    bit = 1 if horizontal else 2
    ops = ["mov.w 0x8c000200,r3", "mov.l r3,@(8,r15)", "mov.l @(20,r15),r0",
           "mov #36,r1", "mov.b @(r0,r1),r0", "extu.b r0,r0", f"tst #{bit},r0", ""]
    if horizontal:
        ops.append("bra 0x8c000012")
    ops += ["mov.l @(8,r15),r2", "neg r2,r2", "mov.l r2,@(8,r15)"]
    if horizontal:
        ops += ["mov.w @(6,r15),r0", "neg r0,r0", "mov.w r0,@(6,r15)"]
    ops[7] = f"bt 0x{0x8c000000 + 2*len(ops):x}"
    ops += ["mov.l @(20,r15),r1", "mov.w 0x8c000204,r0", "mov.l @(r0,r1),r2",
            "mov.l @(8,r15),r3", f"mov.l @({offset},r2),r1", "add r3,r1", f"mov.l r1,@({offset},r2)"]
    src = "static void fn_8c000000__resume(Ctx& c, Memory& m) {\n"
    for i, op in enumerate(ops):
        src += f"    // 0x{0x8c000000+i*2:x}: {op}\n"
        if i == 0:
            src += "    c.r[3] = static_cast<std::uint32_t>(1024);\n"
        if i == len(ops)-6:
            src += "    c.r[0] = static_cast<std::uint32_t>(136);\n"
    return src + f"    m.write32(c.r[2] + {offset}u, c.r[1]);\n    {accel._MOTION[0]}\n}}\n"


class StackAccelTests(unittest.TestCase):
    def test_only_final_velocity_store_is_gated(self):
        for horizontal, offset in ((True, 8), (False, 12)):
            source = sample(horizontal)
            out = accel.apply(source, "lab::")
            self.assertEqual(out.count("lab::phys_inline_accel_allow"), 1)
            self.assertIn(f"9u, {offset}u, c.r[2], c.r[1]", out)
            self.assertIn(f"else\n        c.r[1] = m.read32(c.r[2] + {offset}u);", out)
            self.assertTrue(out.startswith(source.split("    m.write32")[0]))
            self.assertEqual(accel.apply(out, "lab::"), out)

    def test_other_arithmetic_not_matched(self):
        for old, new in (("1024", "0"), ("1024", "131073"), ("136", "140"),
                         ("#36", "#37"), ("#1,r0", "#2,r0"), ("neg r2", "not r2"),
                         ("r2,@(8,r15)", "r2,@(4,r15)"), ("@(6,r15)", "@(8,r15)"),
                         ("@(20,r15),r1", "@(16,r15),r1"), ("add r3", "sub r3"),
                         (accel._MOTION[0], "another_call();")):
            with self.subTest(old=old):
                src = sample(True)
                self.assertIn(old, src)
                src = src.replace(old, new)
                self.assertEqual(accel.apply(src, "lab::"), src)


if __name__ == "__main__":
    unittest.main()
