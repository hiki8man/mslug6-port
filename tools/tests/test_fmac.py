"""Synthetic SH-4 partition fixtures, including native hooks and resume entries."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from fmac import specialize
from split_generated_unit import split
import translate


UNIT = """namespace dream::gen {
static void first__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {
    if (resume_pc) goto L_4;
    hook();
L_4:
    c.fr[1] = fp::fmac(c.fr[0], c.fr[2], c.fr[1]);
}
static void first__fp0(Ctx& c, Memory& m) {
    c.fr[1] = fp::fmac(c.fr[0], c.fr[2], c.fr[1]);
}
void first(Ctx& c, Memory& m) { if (hle(c, m)) return; first__resume(c, m, 0); }
static void second__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {
    first(c, m);
}
void second(Ctx& c, Memory& m) { second__resume(c, m, 0); }
namespace {
const FunctionEntry kTable[] = {
    {0x1u, &first, nullptr, 0, 0x5u, &first__resume},
    {0x6u, &second, nullptr, 0, 0x8u, &second__resume},
};
struct Registrar {
    Registrar() { register_functions(kTable, sizeof kTable / sizeof kTable[0]); }
} registrar;
}
}
"""


class TestFmac(unittest.TestCase):
    def test_binds_only_fmac_bodies_before_registration(self):
        result = specialize(UNIT)
        self.assertEqual(result.count("fp::has_fma3()"), 1)
        self.assertEqual(result.count("fp::fmac("), 2)
        self.assertEqual(result.count("fp::fmac_fma3("), 2)
        for suffix in ("resume", "fp0"):
            name = f"first__{suffix}"
            self.assertIn(f"static auto {name}_entry = &{name}_soft;", result)
            bind = f"{name}_entry = &{name}_fma3;"
            self.assertLess(result.index(bind), result.index("register_functions("))
        self.assertIn("first__resume_entry(c, m, resume_pc);", result)
        self.assertIn("first__fp0_entry(c, m);", result)
        self.assertEqual(result.count("goto L_4;"), 2)
        self.assertEqual(result.count("hle(c, m)"), 1)
        self.assertIn("&first__resume}", result)
        self.assertNotIn("second__resume_entry", result)

    def test_split_applies_hook_before_cloning(self):
        with tempfile.TemporaryDirectory() as folder:
            unit = Path(folder) / "unit.cpp"
            unit.write_text(UNIT, encoding="utf-8")
            split(unit, unit.with_suffix(""), 2, lambda text: text.replace("hook();", "native();"))
            first = unit.with_name("unit_00.cpp").read_text(encoding="utf-8")
            second = unit.with_name("unit_01.cpp").read_text(encoding="utf-8")
            self.assertEqual(first.count("native();"), 2)
            self.assertNotIn("second__", first)
            self.assertNotIn("first__resume_entry", second)
            self.assertNotIn("fma3", second)

    def test_no_fmac_is_byte_identical(self):
        plain = UNIT.replace("fp::fmac(", "other(")
        self.assertEqual(specialize(plain), plain)

    def test_memory_passes_run_after_fmac_for_main_and_relocated_units(self):
        moves = ("    // 0x00000004: mov.l @r1,r2\n"
                 "    c.r[2] = m.read32(c.r[1]);\n"
                 "    // 0x00000006: mov.l @(4,r1),r3\n"
                 "    c.r[3] = m.read32(c.r[1] + 4u);\n")
        template = UNIT.replace("L_4:\n", "L_4:\n" + moves)
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            args = ["translate.py", "--translator", "dummy", "--config", "game.toml",
                    "--id", "demo", "--out", folder, "--reloc", "overlay"]
            for switches, expected in (([], 0), (["--sq-loop"], 0),
                                       (["--sq-loop", "--ram-groups"], 2)):
                for name in ("demo.cpp", "overlay.cpp"):
                    (out / name).write_text(template, encoding="utf-8")
                with patch.object(sys, "argv", args + switches), \
                        patch.object(translate.subprocess, "run") as run:
                    translate.main()
                self.assertNotIn("--sq-loop", run.call_args.args[0])
                self.assertNotIn("--ram-groups", run.call_args.args[0])
                for name in ("demo_part_00.cpp", "overlay.cpp"):
                    text = (out / name).read_text(encoding="utf-8")
                    self.assertEqual(text.count("m.ram_group<8, 4, false>"), expected)
                    self.assertEqual(text.count("c.r[2] = m.read32(c.r[1]);"), 2)
                    self.assertEqual(text.count("L_4:"), 2)

    def test_replay_hooks_are_opt_in_and_preserved_through_specialization(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            args = ["translate.py", "--translator", "dummy", "--config", "game.toml",
                    "--id", "demo", "--out", folder]
            for enabled in (False, True):
                opts = ["--replay-hooks"] if enabled else []
                hook = "ReplayScope probe(1, 0); " if enabled else ""
                call = "first__resume(c, m, 0);"
                (out / "demo.cpp").write_text(UNIT.replace(call, hook + call), encoding="utf-8")
                with patch.object(sys, "argv", args + opts), \
                        patch.object(translate.subprocess, "run") as run:
                    translate.main()
                self.assertEqual("--replay-hooks" in run.call_args.args[0], enabled)
                result = (out / "demo_part_00.cpp").read_text(encoding="utf-8")
                self.assertEqual(result.count("ReplayScope probe"), int(enabled))

    def test_relocated_unit_is_specialized_independently(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            main = out / "demo.cpp"
            overlay = out / "demo_reloc_8c010004_2.cpp"
            main.write_text(UNIT.replace("fp::fmac(", "other("), encoding="utf-8")
            overlay.write_text(UNIT, encoding="utf-8")
            args = ["translate.py", "--translator", "dummy", "--config", "game.toml",
                    "--id", "demo", "--out", folder, "--reloc", overlay.stem]
            with patch.object(sys, "argv", args), patch.object(translate.subprocess, "run"):
                translate.main()
            result = overlay.read_text(encoding="utf-8")
            self.assertEqual(result, specialize(UNIT))
            self.assertEqual(result.count("fp::has_fma3()"), 1)
            self.assertNotIn("fma3", (out / "demo_part_00.cpp").read_text(encoding="utf-8"))
