"""P3-M event script recognizer, using an artificial translated controller."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import event_timing


def controller(offset=0, start=0x8c100000):
    def pc(index):
        return f"0x{start + index * 2:08x}"

    row = ["mov.w @(2,r15),r0", "extu.w r0,r0", "mov r0,r3",
           "shll r0", "shll2 r3", "add r3,r0"]
    field = f"@({offset},r3)" if offset else "@r3"
    value = "r0" if offset else "r3"
    ops = ["nop"] * 120
    ops[:8] = ["mov.l r8,@-r15", "sts.l pr,@-r15", "add #-12,r15",
               "mov.l r4,@(8,r15)", "mov.l @(8,r15),r1", "mov.w 0x8c000400,r0",
               "mov.l @(r0,r1),r3", "mov.l r3,@(4,r15)"]
    ops[8] = "mov #0,r0"
    ops[15] = "bra " + pc(41)
    for i in (16, 28, 41, 55, 67):
        ops[i:i+6] = row
    ops[23:28] = ["mov.w @(r0,r1),r2", "mov.l @(4,r15),r3", f"mov.w {field},{value}",
                  f"cmp/eq {value},r2", "bf " + pc(38)]
    ops[34] = "mov #1,r2"
    ops[36:38] = ["add r0,r3", "mov.w r2,@r3"]
    ops[50:52] = ["cmp/eq #19,r0", "bf " + pc(16)]
    ops[62:65] = ["mov.w @(r0,r1),r0", "extu.w r0,r0", "cmp/eq #1,r0"]
    ops[74] = "mov.w @(r0,r2),r0"
    ops[84] = "braf r0"
    ops[95:98] = [ops[50], "bt " + pc(98), "bra " + pc(55)]
    ops[-8:] = ["mov.l @(4,r15),r2", "mov.w " + field.replace("r3", "r2") + ",r0",
                "add #1,r0", "mov.w r0," + field.replace("r3", "r2"),
                "add #12,r15", "lds.l @r15+,pr", "mov.l @r15+,r8", "rts"]
    columns = {22: (1, 2), 35: (3, 4), 47: (1, 0), 61: (1, 4), 73: (2, 0)}
    src = f"static void fn_{start:08x}__resume(Ctx& c, Memory& m, unsigned resume_pc) {{\n"
    for i, op in enumerate(ops):
        if i in columns:
            op = f"mov.l 0x8c000500,r{columns[i][0]}"
        src += f"    // {pc(i)}: {op}\n"
        if i == 5:
            src += "    c.r[0] = static_cast<std::uint32_t>(176);\n"
        if i in columns:
            reg, column = columns[i]
            src += f"    c.r[{reg}] = {0x8c234000+column:#x}u;\n"
    return src + "}\n"


class TestEventTiming(unittest.TestCase):
    def test_one_gate_before_reset_and_balanced_return(self):
        source = controller() + controller(4, 0x8c201000)
        result = event_timing.apply(source, "clock::")
        self.assertEqual(result.count("clock::hold_private_clock"), 2)
        for base, field in ((0x8c100000, "c.r[3]"), (0x8c201000, "c.r[3] + 4u")):
            site = base + 114 * 2
            label = f"event_wait_{site:x}"
            self.assertIn(f"if (m.read16({field}) && clock::hold_private_clock({field}, {site:#x}u)) goto {label};\n"
                          f"    // {base + 16:#x}: mov #0,r0", result)
            self.assertIn(f"{label}:\n    // {site + 4:#x}: add #12,r15", result)

    def test_unrelated_callbacks_remain_unchanged(self):
        for old, new in (("176", "180"), ("shll2 r3", "shll r3"), ("0x8c234004", "0x8c234002"),
                         ("mov #1,r2", "mov #0,r2"), ("mov.w r0,@(4,r2)", "mov.w r0,@(6,r2)"),
                         ("braf r0", "nop"), ("cmp/eq #19", "cmp/eq #3"),
                         ("add #12,r15", "add #8,r15")):
            with self.subTest(old=old):
                source = controller(4)
                self.assertIn(old, source)
                source = source.replace(old, new, 1)
                self.assertEqual(event_timing.apply(source, "clock::"), source)


if __name__ == "__main__":
    unittest.main()
