"""Synthetic translation anchors, never generated game code."""
from dataclasses import replace
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from native_sdk import return_fingerprint
from native_registry import Group, register
from native_switch import Switch, bind_switch


def costs(*values):
    return "".join(f"    c.cycles += {n};\n" for n in values)


def fixture(kind):
    text = ("static void synthetic__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {\n"
            "    deliver_irq(c, m);\n"
            "L_00001000:\n")
    if kind == "Fiber":
        ptr = "    c.r[0] = m.read32(c.gbr + 0u);\n"
        text += (ptr + "    // 0x00001016: save\n" + costs(91, 23)
                 + "    // 0x000010c8: switch\n" + costs(25, 1, 9, 11, 7, 6, 1)
                 + "    deliver_irq(c, m);\n" + ptr + "    // 0x00001104: restore\n"
                 + costs(8, 23, 62) + "    // 0x00001196: reload\n" + costs(8))
    elif kind == "Yield":
        text += (costs(9, 1, 6, 1, 9) + "L_00001026:\n"
                 "    c.r[2] = 0x00002000u;\n"
                 "    c.r[8] = 0x00003000u;\n"
                 "    c.r[1] = 0x00004000u;\n"
                 "    // 0x00001036: jsr @r1\n" + costs(13) + "    timer();\n" + costs(11, 7))
    else:
        loop, callback, end, reg, offset = {
            "Task02": (0x12, 0x34, 0x54, 2, 0),
            "Task3": (0x10, 0x26, 0x46, 3, 384),
            "Task4": (0x10, 0x2c, 0x4c, 3, 512),
        }[kind]
        text += (costs(7) + f"L_{0x1000 + loop:08x}:\n"
                 f"    c.r[{reg}] = 0x{0x2000 + offset:08x}u;\n"
                 + costs(17 if reg == 2 else 11, 1, 2)
                 + f"L_{0x1000 + callback:08x}:\n"
                 "    call_indirect(c, m, target);\n"
                 + costs(9, 4, 4, 4, 1) + "    deliver_irq(c, m);\n"
                 + f"L_{0x1000 + end:08x}:\n" + costs(7))
    text += "}\n"
    return text, Switch(0x1000, return_fingerprint(text, "synthetic"), kind, "synthetic")


class SwitchBindings(unittest.TestCase):
    def test_fiber_keeps_the_switch_and_final_reload_in_aot(self):
        text, site = fixture("Fiber")
        bound = bind_switch(text, [site])
        self.assertLess(bound.index("try_save_fiber"), bound.index("save\n"))
        self.assertIn("    }\n    // 0x000010c8: switch", bound)
        self.assertLess(bound.index("switch\n"), bound.index("try_restore_fiber"))
        self.assertIn("    }\n    // 0x00001196: reload", bound)

    def test_yield_keeps_timer_call_after_the_verified_branch(self):
        text, site = fixture("Yield")
        bound = bind_switch(text, [site])
        self.assertIn("try_prepare_yield(c, m, 0x00002000u, 0x00003000u, 0x00004000u)", bound)
        self.assertIn("c.cycles += 13;\nsy_timer:\n    timer();", bound)

    def test_each_scan_resumes_at_its_own_callback_and_tail(self):
        for kind, call, tail in (("Task02", 0x1034, 0x1054), ("Task3", 0x1026, 0x1046),
                                 ("Task4", 0x102c, 0x104c)):
            text, site = fixture(kind)
            bound = bind_switch(text, [site])
            self.assertIn("try_scan_slots(c, m, 0x00002000u", bound)
            self.assertIn(f"Callback) goto L_{call:08x}", bound)
            self.assertIn(f"Done) goto L_{tail:08x}", bound)

    def test_rejects_stale_digests_changed_charges_missing_polls_and_rebinding(self):
        for kind in ("Task02", "Task3", "Task4", "Fiber", "Yield"):
            text, site = fixture(kind)
            crlf = text.replace("\n", "\r\n")
            bound = bind_switch(text, [site])
            group = Group("switch", "v1", (site,))
            self.assertEqual(register(text, [group], {"switch": "v1"})[0], bound)
            self.assertEqual(bind_switch(crlf, [site]), bound.replace("\n", "\r\n"))
            with self.assertRaises(ValueError):
                bind_switch(text, [replace(site, digest="")])
            invalid = (text.replace("c.cycles += ", "c.cycles += 100", 1),
                       text.replace("deliver_irq", "missing", 1), bound)
            for body in invalid:
                changed = replace(site, digest=return_fingerprint(body, site.symbol))
                with self.assertRaises(ValueError):
                    bind_switch(body, [changed])
