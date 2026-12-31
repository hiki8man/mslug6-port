"""Synthetic ADX label, scheduler and FMAC cloning tests."""
from dataclasses import replace
from pathlib import Path
import re
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from fmac import specialize
from native_adx import ADX_593_V1, Decoder, bind
from native_registry import Group, Unit
from native_sdk import Leaf, fingerprint


MONO, STEREO = 0x1000, 0x2000
LOOPS = {MONO: (0x1086,), STEREO: (0x20ba, 0x214c)}
HIGH, LOW = 0x3000, 0x3400


def fragment(entry, index, fp0):
    pc = LOOPS[entry][index]
    mono = entry == MONO
    tail = pc + (0x52 if mono else 0x4e)
    dst = 12 if index else 6
    mode = "0" if fp0 else "?"
    a, b, c, d = (45, 54, 33, 36) if mono else [(44, 53, 30, 33), (42, 51, 30, 33)][index]
    charge = str(d) if fp0 else (
        f"((c.fpscr & FPSCR_PR) ? ((c.fpscr & FPSCR_SZ) ? {a} : {b}) : "
        f"((c.fpscr & FPSCR_SZ) ? {c} : {d}))")
    result = [f"L_{pc:08x}:",
              f"    // block 0x{pc:08x} fp mode pr={mode} sz={mode}",
              f"    m.read8(c.r[{13 if mono else 10}]);"]
    for address in [HIGH, LOW]:
        result += [f"    c.r[0] = 0x{address:08x}u;",
                   "    fp::fmac(a, b, c); fp::fmac(x, y, z);",
                   f"    m.write16(c.r[{dst}], fp::ftrc(c.fr[1]));"]
    result += [f"    c.cycles += {charge};", "    {", "        const bool taken = !c.t;"]
    if mono:
        result += ["        if (taken) { c.cycles += 1; }", "        m.write32(c.r[15], c.r[3]);"]
    else:
        result.append(f"        c.r[{dst}] += static_cast<std::uint32_t>(2);")
    result += ["        if (taken) { if (c.cycles >= c.next_event) "
               f"{{ c.pc = 0x{pc:08x}u; deliver_irq(c, m); }} goto L_{pc:08x}; }}", "    }"]
    if not fp0:
        result.append(f"L_{tail:08x}:")
    return result + [f"    // block 0x{tail:08x} fp mode pr={mode} sz={mode}"]


def unit(entry, fp0):
    args = "__fp0(Ctx& c, Memory& m)" if fp0 else (
        "__resume(Ctx& c, Memory& m, std::uint32_t resume_pc)")
    lines = [f"static void fn_{entry:08x}{args} {{",
             "    if (c.cycles >= c.next_event) deliver_irq(c, m);"]
    if not fp0:
        lines += ["    if (resume_pc) {", "        switch (resume_pc) {"]
        lines += [f"            case 0x{pc:08x}u: goto L_{pc:08x};" for pc in LOOPS[entry]]
        lines += ["            default: resume_miss(c, m, resume_pc); return;",
                  "        }", "    }", f"L_{entry:08x}:"]
    lines.append(f"    // block 0x{entry:08x} fp mode")
    for index in range(len(LOOPS[entry])):
        lines.append("    prepare();")
        lines.extend(fragment(entry, index, fp0))
    return "\n".join([*lines, "    finish();", "}", ""])


SOURCE = "".join(unit(e, fp0) for e in LOOPS for fp0 in (False, True))


def reviewed(source=SOURCE):
    return [Decoder(ADX_593_V1, e, loops, HIGH, LOW, fingerprint(source, e),
                    fingerprint(source, e, fp0=True)) for e, loops in LOOPS.items()]


class AdxBindings(unittest.TestCase):
    def test_registered_decoder_requires_and_reserves_both_modes(self):
        group = Group("adx", ADX_593_V1, tuple(reviewed()))
        spec = Unit((group,), {"adx": ADX_593_V1})
        out, report = spec.apply(SOURCE)
        self.assertEqual(out, bind(SOURCE, reviewed(), strict=True))
        self.assertEqual(report.totals(), {"bound": 2})
        partial = SOURCE.replace(unit(STEREO, True), "")
        out, report = spec.apply(partial)
        self.assertEqual(out, partial)
        self.assertEqual(report.totals(), {"translation": 2})
        for fp0 in (True, False):
            leaf = Leaf(MONO, "try_leaf", fingerprint(SOURCE, MONO, fp0=fp0), fp0=fp0)
            with self.assertRaisesRegex(ValueError, "duplicate SDK site"):
                Unit((group, Group("leaf", "v1", (leaf,))), {}).apply(SOURCE)

    def test_only_fallthrough_is_hooked_in_both_modes(self):
        out = bind(SOURCE, reviewed(), strict=True)
        self.assertEqual(out.count("adx_path{36u, 1u}"), 2)
        self.assertEqual(out.count("adx_path{33u, 0u}"), 4)
        for pc, channel in zip((0x1086, 0x20ba, 0x214c), ("Mono", "Left", "Right")):
            self.assertEqual(out.count(f"AdxChannel::{channel}, {{0x00003000u, 0x00003400u}}"), 2)
            self.assertEqual(out.count(f"goto native_adx_done_{pc:08x};\n    }}\nL_{pc:08x}:"), 2)
            self.assertEqual(out.count(f"native_adx_done_{pc:08x}:;"), 2)
        stripped = re.sub(r"    \{\n        static constexpr [^\n]+\n        if \(::[^\n]+\n"
                          r"    \}\n|native_adx_done_\w+:;\n", "", out)
        self.assertEqual(stripped, SOURCE)
        self.assertEqual(bind(SOURCE.replace("\n", "\r\n"), reviewed(), strict=True),
                         out.replace("\n", "\r\n"))

    def test_all_fmac_variants_preserve_the_same_native_entry_edges(self):
        source = SOURCE + "    Registrar() { register_functions(table, 2); }\n"
        sites = [replace(s, handler="adapter::profile") for s in reviewed()]
        out = specialize(bind(source, sites, strict=True))
        self.assertEqual(out.count("::adapter::profile("), 12)
        self.assertEqual(out.count("deliver_irq(c, m)"), 2 * source.count("deliver_irq(c, m)"))
        self.assertEqual(out.count("fp::fmac("), out.count("fp::fmac_fma3("))
        with self.assertRaises(ValueError):
            bind(out, sites, strict=True)

    def test_a_single_bad_site_keeps_the_complete_batch_on_aot(self):
        first, last = reviewed()
        for changed in [replace(last, version="unknown"), replace(last, high=0x8001),
                        replace(last, low=LOW + 4), replace(last, loops=last.loops[::-1]),
                        replace(last, loops=last.loops[:1]), replace(last, handler="x; return"),
                        replace(last, resume_digest=""), replace(last, fp0_digest=""), first]:
            with self.subTest(site=changed):
                with self.assertRaises(ValueError):
                    bind(SOURCE, [first, changed], strict=True)
                with self.assertWarns(UserWarning):
                    self.assertIs(bind(SOURCE, [first, changed]), SOURCE)

    def test_structural_drift_is_rejected_even_with_new_fingerprints(self):
        for old, new in [("c.cycles += 36;", "c.cycles += 35;"),
                         ("c.cycles += 1;", "c.cycles += 2;"),
                         ("const bool taken = !c.t;", "const bool taken = c.t;"),
                         ("c.pc = 0x0000214cu;", "c.pc = 0x000020bau;"),
                         ("m.write32(c.r[15], c.r[3]);", "other();"),
                         ("L_00001086:\n", "L_00001086:\nL_00001086:\n"),
                         ("L_000020ba:\n", "L_000020bb:\n"),
                         ("case 0x0000214cu: goto L_0000214c;", ""),
                         ("// block 0x0000219a ", "// block 0x0000219c "),
                         ("prepare();", "trace_return(c, m, 0);"),
                         ("fp::fmac(", "other("), ("m.write16(c.r[12]", "m.write16(c.r[6]")]:
            changed = SOURCE.replace(old, new, 1)
            self.assertNotEqual(changed, SOURCE)
            with self.subTest(old=old), self.assertRaises(ValueError):
                bind(changed, reviewed(changed), strict=True)
