"""Exercise binding on synthetic emitter-shaped text, with no game payload."""
from dataclasses import replace
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from native_bulk import Binding, bind
from native_registry import Group, register
from native_sdk import fingerprint


def fixture(op="Copy1", fp0=False):
    marker, costs = {
        "Copy1": ("mov.b @r5+,r0", [4, 3]),
        "QuickEven": ("mov.l @(r0,r2),r0 (delay slot)", [8] + [2] * 15 + [1, 3]),
    }[op]
    pc = 0x1000
    table = 0x2000 if op == "QuickEven" else 0
    suffix = ("__fp0(Ctx& c, Memory& m)" if fp0 else
              "__resume(Ctx& c, Memory& m, std::uint32_t resume_pc)")
    src = f"static void fn_{pc:08x}{suffix} {{\n"
    if fp0:
        src += "    constexpr std::uint32_t resume_pc = 0;\n"
    addr = ("" if fp0 else "resume_pc ? resume_pc : ") + f"0x{pc:08x}u"
    src += "    if (c.cycles >= c.next_event) { c.pc = " + addr + "; deliver_irq(c, m); }\n"
    src += f"    // 0x{pc:08x}: {marker}\n"
    if table:
        src += f"    c.r[3] = 0x{table:08x}u;\n"
    src += "".join(f"    c.cycles += {n};\n" for n in costs)
    if not table:
        src += "    if (c.cycles >= c.next_event) deliver_irq(c, m);\n"
    src += "}\n"
    return src, Binding(pc, op, fingerprint(src, pc, fp0=fp0), table, fp0)


class NativeBulkTests(unittest.TestCase):
    def test_regular_and_fp0_enter_only_after_the_poll(self):
        text, normal = fixture()
        fp, fast = fixture(fp0=True)
        out = bind((text + fp).replace("\n", "\r\n"), [normal, fast])
        group = Group("memory", "v1", (normal, fast))
        bound, report = register(text + fp, [group], {"memory": "v1"})
        self.assertEqual(bound, out.replace("\r\n", "\n"))
        self.assertEqual(report.totals(), {"bound": 2})
        self.assertEqual(out.count("!resume_pc && ::dream::native::bulk::try_bulk"), 2)
        self.assertEqual(out.count("deliver_irq(c, m)"), 4)
        self.assertLess(out.index("deliver_irq"), out.index("try_bulk"))
        self.assertLess(out.index("try_bulk"), out.index("mov.b"))
        self.assertNotIn("\n", out.replace("\r\n", ""))

    def test_mismatched_width_or_duplicate_site_is_rejected(self):
        text, site = fixture()
        for sites in ([site, site], [replace(site, op="Copy2")],
                      [replace(site, table=4)], [replace(site, digest="0" * 64)]):
            with self.assertRaises(ValueError):
                bind(text, sites)
        bound = bind(text, [site])
        with self.assertRaises(ValueError):
            bind(bound, [replace(site, digest=fingerprint(bound, site.entry))])

    def test_table_and_pair_parity_are_both_verified(self):
        text, site = fixture("QuickEven")
        self.assertIn("Op::QuickEven, 0x00002000u", bind(text, [site]))
        for other in (replace(site, table=0x2004), replace(site, op="QuickOdd")):
            with self.assertRaises(ValueError):
                bind(text, [other])

    def test_changed_timing_retains_the_entire_group_in_aot(self):
        text, site = fixture()
        fp, fast = fixture(fp0=True)
        for edit in (fp.replace("+= 4;", "+= 8;"),
                     fp.replace("deliver_irq", "other", 1),
                     fp.replace("c.pc = 0x00001000u", "c.pc = 0x00001002u")):
            changed = replace(fast, digest=fingerprint(edit, fast.entry, fp0=True))
            group = Group("memory", "reviewed", (site, changed), bind)
            out, report = register(text + edit, [group], {"memory": "reviewed"})
            self.assertEqual(out, text + edit)
            self.assertEqual(report.totals()["translation"], 2)


if __name__ == "__main__":
    unittest.main()
