"""Synthetic emitter fragments for optional SH-4 dispatch entries."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dispatch_returns import specialize


REGISTRAR = """struct Registrar {
    Registrar() { register_functions(kTable, sizeof kTable / sizeof kTable[0]); }
} registrar;
"""
CALLER = """static void fn_00001000__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {
    if (c.cycles >= c.next_event) { c.pc = resume_pc; deliver_irq(c, m); }
    fn_00002000(c, m);
    fn_00003000(c, m);
    call_indirect(c, m, target);
    call_indirect(c, m, 0x00004000u);
    if (!resume_pc && rts_target != entry_pr) nonlocal_return(c, m, rts_target);
    return;
}
void fn_00001000(Ctx& c, Memory& m) { fn_00001000__resume(c, m, 0); }
"""
RTE = """static void fn_00002000__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {
    c.pc = 0x00002004u; if (rte(c, m)) return; nonlocal_return(c, m, c.pc);
}
void fn_00002000(Ctx& c, Memory& m) { fn_00002000__resume(c, m, 0); }
"""


class TestDispatchReturns(unittest.TestCase):
    def test_original_entries_survive_and_clones_propagate_all_transfers(self):
        text, bound = specialize(CALLER + RTE + REGISTRAR, ["fn_00001000", "fn_00002000"])
        self.assertEqual(bound, ("fn_00001000", "fn_00002000"))
        self.assertIn(CALLER + RTE, text)
        clone = text.split("static bool fn_00001000__dispatch", 1)[1]
        self.assertIn("if (dispatch_poll(c, m)) { return true; }", clone)
        for arg in ("&fn_00002000", "target", "0x00004000u"):
            self.assertIn(f"if (dispatch_call(c, m, {arg})) {{ return true; }}", clone)
        self.assertIn("fn_00003000(c, m);", clone)
        self.assertIn("if (!resume_pc && rts_target != entry_pr) "
                      "{ c.pc = rts_target; return true; }", clone)
        self.assertIn("return false;", clone)
        self.assertIn("c.pc = 0x00002004u; return dispatch_rte(c, m);", clone)
        self.assertNotIn("nonlocal_return(", clone)
        self.assertLess(clone.index("register_functions("),
                        clone.index("register_dispatch_entries("))

    def test_unselected_and_custom_wrappers_are_never_bound(self):
        custom = RTE.replace("{ fn_00002000__resume",
                             "{ if (hook(c, m)) return; fn_00002000__resume")
        src = CALLER + custom + REGISTRAR
        self.assertEqual(specialize(src, ["fn_00002000"]), (src, ()))
        text, bound = specialize(src, ["fn_00001000", "fn_00002000"])
        self.assertEqual(bound, ("fn_00001000",))
        self.assertIn(custom, text)
        self.assertNotIn("fn_00002000__dispatch", text)
        self.assertEqual(text.count("fn_00002000__resume(c, m, 0);"), 1)

    def test_fp0_only_runs_on_a_fresh_entry(self):
        guard = "(c.fpscr & (FPSCR_PR | FPSCR_SZ)) == 0"
        fast = "static void fn_00002000__fp0(Ctx& c, Memory& m) {\n    return;\n}\n"
        src = RTE.replace("void fn_00002000(", fast + "void fn_00002000(")
        src = src.replace("{ fn_00002000__resume",
                          f"{{ if ({guard}) {{ fn_00002000__fp0(c, m); return; }} fn_00002000__resume")
        text, _ = specialize(src + REGISTRAR, ["fn_00002000"])
        self.assertIn(f"if (!resume_pc && {guard}) return fn_00002000__dispatch_fp0(c, m);", text)

    def test_unrecognized_transfer_keeps_original_abi(self):
        src = CALLER.replace("rts_target);", "other_target);") + REGISTRAR
        self.assertEqual(specialize(src, ["fn_00001000"]), (src, ()))
