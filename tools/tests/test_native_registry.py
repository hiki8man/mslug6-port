from dataclasses import replace
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import native_sdk
import translate
from native_registry import Group, Unit, register
from native_switch import Switch


def strict_bind(source, sites):
    return native_sdk.bind(source, sites, strict=True)


def make(pc):
    return f"""static void fn_{pc:08x}__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {{
    if (c.cycles >= c.next_event) deliver_irq(c, m);
    if (resume_pc) goto L_{pc:08x};
L_{pc:08x}:
    next();
    // 0x{pc+2:08x}: tail
    done();
}}
"""


class Registry(unittest.TestCase):
    def setUp(self):
        self.src = make(4) + make(12) + make(24)

        def site(pc):
            return native_sdk.Fragment(pc, pc, pc + 2, "try_leaf",
                                       native_sdk.fingerprint(self.src, pc))

        self.a = Group("a", "rev1", (site(4), site(12)), strict_bind, ((40, 0),))
        self.b = Group("b", "rev2", (site(24),), strict_bind)
        self.rev = {"a": "rev1", "b": "rev2"}

    def test_mismatch(self):
        for revision, read, reason in [
                ({}, None, "disabled"), ({"a": "other"}, None, "revision"),
                (self.rev, None, "literal"), (self.rev, {}.get, "literal"),
                (self.rev, {40: 1}.get, "literal")]:
            out, report = register(self.src, [self.a], revision, read32=read)
            self.assertEqual(out, self.src)
            self.assertEqual(report.totals(), {reason: 2})
        with self.assertRaisesRegex(ValueError, "literal"):
            register(self.src, [self.a], self.rev, strict=True)

    def test_transaction(self):
        src = self.src.replace(make(12), make(12).replace("next", "changed"))
        out, report = register(src, [self.a, self.b], self.rev, read32={40: 0}.get)
        self.assertEqual(out, strict_bind(src, self.b.sites))
        self.assertEqual(report.totals(), {"translation": 2, "bound": 1})
        with self.assertRaisesRegex(ValueError, "translation"):
            register(src, [self.a], self.rev, read32={40: 0}.get, strict=True)

    def test_builtin_binders_always_reject_partial_edits(self):
        src = self.src.replace(make(12), make(12).replace("next", "changed"))
        for binder in (None, native_sdk.bind):
            a = replace(self.a, bind=binder)
            out, report = Unit((a,), self.rev, {40: 0}.get).apply(src)
            self.assertEqual(out, src)
            self.assertEqual(report.totals(), {"translation": 2})

    def test_same_digest_observer_and_replacement_commit_together(self):
        site, = self.b.sites
        observe = native_sdk.Request(site.entry, "note", site.digest)
        pair = Group("b", "rev2", (site, observe))
        out, report = register(self.src, [pair], self.rev)
        self.assertEqual(out, strict_bind(self.src, pair.sites))
        self.assertLess(out.index("note("), out.index("try_leaf("))
        self.assertEqual(report.totals(), {"bound": 2})
        for groups in [[self.b, Group("other", "rev2", (observe,))],
                       [replace(pair, sites=(site, replace(observe, digest="0" * 64)))],
                       [replace(pair, sites=(site, observe, observe))]]:
            with self.assertRaisesRegex(ValueError, "duplicate SDK site"):
                register(self.src, groups, self.rev)

    def test_configuration(self):
        for groups in [[self.a, self.a], [self.a, replace(self.a, name="c")],
                       [Group("mix", "v1", (self.b.sites[0], Switch(4, "0"*64, "Yield")))],
                       [replace(self.b, literals=((3, 0),))], [replace(self.b, sites=())]]:
            with self.assertRaises(ValueError):
                register(self.src, groups, self.rev)

    def test_independent_groups_and_disabled_site(self):
        out, report = register(self.src, [self.a, self.b], {"a": "rev1"},
                               read32={40: 0}.get, strict=True)
        self.assertEqual(out, strict_bind(self.src, self.a.sites))
        self.assertEqual(report.totals(), {"bound": 2, "disabled": 1})
        for failed in (None, "", self.src):
            bad = replace(self.b, bind=lambda source, sites: failed)
            out, report = register(self.src, [bad], self.rev)
            self.assertEqual(out, self.src)
            self.assertEqual(report.totals(), {"translation": 1})


class TranslationHook(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.report = self.root / "sdk-bindings.json"
        self.hook = self.root / "hook.py"
        self.src = make(4) + """void fn_00000004(Ctx& c, Memory& m) { fn_00000004__resume(c, m, 0); }
namespace {
const FunctionEntry kTable[] = {
    {0x4u, &fn_00000004, nullptr, 0, 0x6u, &fn_00000004__resume},
};
}
"""
        self.setup = f"""from native_registry import Unit, Group
from native_sdk import Fragment
site = Fragment(4, 4, 6, "try_leaf", "{native_sdk.fingerprint(self.src, 4)}")
groups = (Group("entry", "v1", (site,)),)
"""

    def build(self, body=None):
        for name in ("demo", "overlay", "other"):
            (self.root / f"{name}.cpp").write_text(self.src, encoding="utf-8")
        args = ["translate.py", "--translator", "dummy", "--config", "game.toml",
                "--out", str(self.root), "--id", "demo", "--reloc", "overlay", "--reloc", "other"]
        if body is not None:
            self.hook.write_text(body, encoding="utf-8")
            args += ["--hook", str(self.hook)]
        with patch.object(sys, "argv", args), patch.object(sys, "path", sys.path.copy()), \
                patch.object(translate.subprocess, "run"):
            translate.main()
        return json.loads(self.report.read_bytes())

    def read(self, name):
        return (self.root / f"{name}.cpp").read_text(encoding="utf-8")

    def test_optional_legacy_and_explicit_overlays(self):
        hook = self.setup + """
def apply(source):
    return "// legacy\\n" + source
sdk_units = {"demo": Unit(groups, {"entry": "v1"}),
             "overlay": Unit(groups, {"entry": "other"}), "other": Unit(groups, {})}
"""
        data = self.build(hook)
        self.assertTrue(data["legacy_hook"])
        self.assertEqual(data["totals"], {"sites": 3, "bound": 1, "disabled": 1, "mismatch": 1})
        self.assertEqual(data["units"]["overlay"]["groups"][0]["result"], "revision")
        self.assertTrue(self.read("demo_part_00").startswith("// legacy"))
        self.assertIn("try_leaf(", self.read("demo_part_00"))
        self.assertEqual(self.read("overlay"), self.src)
        self.assertEqual(self.read("other"), self.src)
        first = self.report.read_bytes()
        self.build(hook)
        self.assertEqual(first, self.report.read_bytes())

    def test_only_the_selected_unit_is_patched(self):
        data = self.build(self.setup + 'sdk_units = {"overlay": Unit(groups, {"entry": "v1"})}')
        self.assertFalse(data["legacy_hook"])
        self.assertEqual(data["totals"]["bound"], 1)
        self.assertNotIn("try_leaf(", self.read("demo_part_00"))
        self.assertIn("try_leaf(", self.read("overlay"))
        self.assertEqual(self.read("other"), self.src)
        for hook in (None, "def apply(source): return source"):
            self.assertEqual(self.build(hook)["totals"]["sites"], 0)
            self.assertEqual(self.read("overlay"), self.src)

    def test_errors_do_not_leave_stale_success(self):
        self.build()
        for invalid in ('sdk_units = {"typo": Unit(groups, {})}', 'sdk_units = {"demo": 0}',
                        'sdk_units = {"demo": Unit(groups, {"entry": "v2"}, strict=True)}',
                        'sdk_units = []', 'apply = None', ''):
            with self.assertRaises(ValueError):
                self.build(self.setup + invalid)
            self.assertFalse(self.report.exists())
