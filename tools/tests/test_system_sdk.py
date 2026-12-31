"""System SDK binding tests using synthetic SH-4 translation fragments."""
from dataclasses import replace
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from native_registry import Group, register
from native_sdk import (ReturnCall, TaskScan, bind, bind_return_path, fingerprint,
                        return_fingerprint)


def make_chain():
    names = ("dispatch", "fn_00100000", "yield_inner", "switch_task")
    source = ""
    for i, name in enumerate(names[:-1]):
        source += (f"static void {name}__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {{\n"
                   f"        c.pc = 0x{0x4000 + 2*i:08x}u; {names[i+1]}(c, m);\n"
                   "        continuation();\n}\n")
    calls = [ReturnCall(name, return_fingerprint(source, name), 0x4000 + 2*i, names[i+1])
             for i, name in enumerate(names[:-1])]
    return source, calls


def make_scan(kind):
    indexed = kind == "Task02"
    group = {"Task02": 0, "Task3": 3, "Task4": 4}[kind]
    literal = 0x8c001000 + group * 128
    costs = (7, 17 if indexed else 11, 1, 2, 9, 4, 4, 4, 1, 7)
    source = ("static void fn_00100000__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {\n"
              "    if (c.cycles >= c.next_event) deliver_irq(c, m);\n"
              "    if (resume_pc) goto L_00100000;\n"
              "L_00100000:\n"
              f"    c.r[{2 if indexed else 3}] = 0x{literal:08x}u;\n"
              + "".join(f"    c.cycles += {n};\n" for n in costs) + "}\n")
    return source, TaskScan(0x100000, fingerprint(source, 0x100000), 0x8c001000, kind)


class TestSystemSDK(unittest.TestCase):
    def test_guards_follow_all_three_calls(self):
        source, calls = make_chain()
        group = Group("return", "v1", tuple(calls))
        out, report = register(source, [group], {"return": "v1"})
        self.assertEqual(out, bind_return_path(source, calls))
        self.assertEqual(report.totals(), {"bound": 3})
        guard = "        if (::dream::sh4::deferred_rte_pending(c)) return;\n"
        for nl in ("\n", "\r\n"):
            translated = source.replace("\n", nl)
            self.assertEqual(bind_return_path(translated, calls),
                             source.replace("        continuation();", guard + "        continuation();")
                             .replace("\n", nl))

    def test_return_chain_must_be_complete_and_verified(self):
        source, calls = make_chain()
        for invalid in (calls[:2], calls[::-1], [calls[0], calls[0], calls[2]],
                        [*calls[:2], replace(calls[2], digest="")],
                        [*calls[:2], replace(calls[2], pc=0x4006)],
                        [*calls[:2], replace(calls[2], callee="other")]):
            with self.assertRaises(ValueError):
                bind_return_path(source, invalid)
        already = bind_return_path(source, calls)
        with self.assertRaises(ValueError):
            bind_return_path(already, [replace(c, digest=return_fingerprint(already, c.caller))
                                       for c in calls])

    def test_scan_follows_entry_poll_and_is_bypassed_by_resume(self):
        for kind in ("Task02", "Task3", "Task4"):
            source, scan = make_scan(kind)
            result = bind(source, [scan], strict=True)
            self.assertIn("goto L_00100000;\n    if (!resume_pc && ", result)
            self.assertIn(f"0x8c001000u, ::dream::native::system::ScanKind::{kind})) "
                          "return;\nL_00100000:", result)
            with self.assertRaises(ValueError):
                bind(source, [scan, scan])

    def test_new_digest_alone_cannot_override_scan_contract(self):
        source, scan = make_scan("Task3")
        for wrong in (source.replace("+= 11;", "+= 10;"), source.replace("r[3]", "r[2]"),
                      source.replace("deliver_irq", "other"), source.replace("1180u", "1200u")):
            reviewed = replace(scan, digest=fingerprint(wrong, scan.entry))
            with self.assertRaises(ValueError):
                bind(wrong, [reviewed], strict=True)
            with self.assertWarns(UserWarning):
                self.assertEqual(bind(wrong, [reviewed]), wrong)
        for wrong in (replace(scan, kind="other"), replace(scan, table_base=0x8c001004)):
            with self.assertRaises(ValueError):
                bind(source, [wrong], strict=True)
