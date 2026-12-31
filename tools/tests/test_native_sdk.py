"""Synthetic translation hook fixtures. No game or external compiler needed."""
from dataclasses import replace
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from native_sdk import DrawCallees, Fragment, Leaf, ProjectionCallee, Request, ShcCopy, bind, fingerprint


SOURCE = """static void fn_00100000__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {
    if (c.cycles >= c.next_event) deliver_irq(c, m);
    if (resume_pc) goto L_00100004;
L_00100000:
    setup();
L_00100004:
    if (more()) goto L_00100004;
    // 0x00100008: tail
    finish();
}
"""
SITE = Fragment(0x100000, 0x100004, 0x100008, "adapter::emit", fingerprint(SOURCE, 0x100000))


class TestNativeSDK(unittest.TestCase):
    def test_clip_entry_only_with_two_reviewed_back_edges(self):
        # Unique charges in the order of the textured layout. Polygon
        # omits the short-strip jump and the unconditional loop jump.
        for polygon in (False, True):
            lines = ["static void fn_00100000__fp0(Ctx& c, Memory& m) {",
                     "    // block 0x00100000 fp mode pr=0 sz=0"]
            for i in range(45):
                if polygon and i in (2, 40):
                    continue
                charge = f"c.cycles += {i+1};"
                if i in (1, 4, 39):
                    test = "c.t" if i == (1 if polygon else 39) else "!c.t"
                    lines.append(f"    const bool taken = {test};")
                    charge = "if (taken) { " + charge + " }"
                if i in (6, 8, 10, 12, 16, 18, 25, 29, 33, 35):
                    charge = "if (!c.t) { " + charge + " }"
                if i in (22, 27, 31, 42):
                    charge = "if (c.t) { " + charge + " }"
                lines.append("    " + charge)
            src = "\n".join([*lines, "    deliver_irq(c, m);", "}", ""])
            hook = Leaf(SITE.entry, "adapter::clip", fingerprint(src, SITE.entry, fp0=True),
                        "clip3d", True)
            out = bind(src, [hook], strict=True)
            self.assertIn("1u + 42u + 43u + 45u, 4u + 15u + 16u + 17u + 22u + 23u + "
                          "25u + 29u + 33u + 39u, 5u + 26u, 6u + 7u + 27u, 30u, 31u, "
                          "34u, 35u + 36u, " + ("40u, 0u" if polygon else "41u, 2u + 40u"), out)
            self.assertLess(out.index("::adapter::clip"), out.index("// block"))
            for token in ("deliver_irq(c, m)", "const bool taken = ", "if (!c.t)"):
                changed = src.replace(token, "if (c.t)" if token == "if (!c.t)" else "unreviewed", 1)
                digest = fingerprint(changed, SITE.entry, fp0=True)
                with self.assertRaisesRegex(ValueError, "unexpected 3D clip timing"):
                    bind(changed, [replace(hook, digest=digest)], strict=True)

    def test_kamui_copy_keeps_the_four_poll_loops_and_resume_dispatch(self):
        # Unique charges expose a misplaced alignment penalty or return cost.
        lines = []
        for i in range(1, 19):
            charge = f"c.cycles += {i};"
            if i in (2, 8, 13):
                charge = "if (!c.t) { " + charge + " goto slow; }"
            lines.append(charge)
            if i in (5, 10, 15, 17):
                lines.append("const bool taken = !c.t;")
                lines.append("if (taken) { deliver_irq(c, m); }")
        src = SOURCE.replace("setup();", "\n    ".join(lines))
        hook = Leaf(SITE.entry, "adapter::copy", fingerprint(src, SITE.entry), "kamui_copy")
        out = bind(src, [hook], strict=True)
        self.assertIn("1u + 3u + 4u, 5u, 6u, 1u + 2u + 7u + 9u, 10u, 11u, "
                      "1u + 2u + 7u + 8u + 12u + 14u, 15u, 16u, "
                      "1u + 2u + 7u + 8u + 12u + 13u, 17u, 18u", out)
        self.assertIn("if (!resume_pc) {", out)
        self.assertLess(out.index("goto L_00100004"), out.index("::adapter::copy"))
        self.assertEqual(out[out.index("L_00100000:"):], src[src.index("L_00100000:"):])
        with self.assertRaisesRegex(ValueError, "whole resumable entry"):
            bind(src, [replace(SITE, start=SITE.entry, digest=hook.digest, timing=hook.timing)],
                 strict=True)
        fp0 = src.replace("__resume(Ctx& c, Memory& m, std::uint32_t resume_pc)",
                          "__fp0(Ctx& c, Memory& m)")
        with self.assertRaisesRegex(ValueError, "whole resumable entry"):
            bind(fp0, [replace(hook, fp0=True, digest=fingerprint(fp0, SITE.entry, fp0=True))],
                 strict=True)
        for token in ("if (!c.t)", "const bool taken = !c.t;", "deliver_irq(c, m); }"):
            bad = src.replace(token, "if (c.t)" if token == "if (!c.t)" else "changed", 1)
            with self.assertRaisesRegex(ValueError, "unexpected Kamui"):
                bind(bad, [replace(hook, digest=fingerprint(bad, SITE.entry))], strict=True)

    def test_instrumented_body_cannot_be_opted_in_by_updating_its_digest(self):
        for trace in ("if (m.observer) m.observer->code(1, 2);", "trace_return(c, m, 0);"):
            src = SOURCE.replace("setup();", trace)
            site = replace(SITE, digest=fingerprint(src, SITE.entry))
            with self.subTest(trace=trace):
                with self.assertRaisesRegex(ValueError, "instrumented translation"):
                    bind(src, [site], strict=True)
                with self.assertWarns(UserWarning):
                    self.assertEqual(bind(src, [site]), src)

    def test_loop_backedge_and_resume_skip_the_fragment(self):
        result = bind(SOURCE, [SITE], strict=True)
        jump = "    if (!resume_pc && ::adapter::emit(c, m)) goto native_tail_00100000_00100008;\n"
        label = "native_tail_00100000_00100008:;\n"
        self.assertIn("setup();\n" + jump + "L_00100004:", result)
        self.assertIn(label + "    // 0x00100008:", result)
        self.assertEqual(result.replace(jump, "").replace(label, ""), SOURCE)

    def test_prefix_runs_after_irq_poll_and_dispatch(self):
        result = bind(SOURCE, [replace(SITE, start=SITE.entry)], strict=True)
        self.assertIn("L_00100000:\n    if (!resume_pc && ::adapter::emit(", result)
        self.assertLess(result.index("deliver_irq"), result.index("::adapter"))
        self.assertLess(result.index("if (resume_pc)"), result.index("::adapter"))

    def test_line_endings(self):
        win = SOURCE.replace("\n", "\r\n")
        self.assertEqual(bind(win, [SITE], strict=True),
                         bind(SOURCE, [SITE], strict=True).replace("\n", "\r\n"))

    def test_change_anywhere_in_routine_leaves_the_original(self):
        for text in ("deliver_irq", "setup", "more", "finish"):
            changed = SOURCE.replace(text, "different")
            with self.assertWarnsRegex(UserWarning, "kept on AOT"):
                self.assertEqual(bind(changed, [SITE]), changed)
            with self.assertRaisesRegex(ValueError, "unverified"):
                bind(changed, [SITE], strict=True)

    def test_bad_metadata_fails_closed(self):
        for args in (dict(start=SITE.tail), dict(start=SITE.entry-2), dict(start=SITE.start+1),
                     dict(handler="x();"), dict(tail=0x100010), dict(entry=0x100002),
                     dict(start=SITE.start-2)):
            with self.subTest(args=args), self.assertWarns(UserWarning):
                self.assertEqual(bind(SOURCE, [replace(SITE, **args)]), SOURCE)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            bind(SOURCE, [SITE, SITE])


def timed_source(blocks):
    start = SOURCE.index("    setup();")
    return SOURCE[:start] + blocks + "\n}\n"


def timed_leaf(source, timing="leaf", fp0=False):
    return Leaf(SITE.entry, SITE.handler, fingerprint(source, SITE.entry, fp0=fp0), timing, fp0)


class TestRequest(unittest.TestCase):
    request = Request(SITE.entry, "adapter::note", SITE.digest)
    call = "    if (!resume_pc) ::adapter::note(c, m);\n"

    def test_observe_after_poll_and_resume_before_any_branch_target(self):
        src = SOURCE.replace("goto L_00100004;", "goto L_00100000;")
        request = replace(self.request, digest=fingerprint(src, SITE.entry))
        expected = src.replace("L_00100000:\n", self.call + "L_00100000:\n")
        for nl in ("\n", "\r\n"):
            self.assertEqual(bind(src.replace("\n", nl), [request], strict=True),
                             expected.replace("\n", nl))

    def test_emitted_switch_and_fp0_prologues(self):
        generic = """static void fn_00100000__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {
    [[maybe_unused]] const std::uint32_t entry_pr = c.pr;
    if (c.cycles >= c.next_event) { c.pc = resume_pc ? resume_pc : 0x00100000u; deliver_irq(c, m); }
    if (resume_pc) {
        switch (resume_pc) {
            case 0x00100000u: goto L_00100000;
            case 0x00100004u: goto L_00100004;
            default: resume_miss(c, m, resume_pc); return;
        }
    }
L_00100000:
    setup();
L_00100004:
    finish();
}
"""
        fp = """static void fn_00100000__fp0(Ctx& c, Memory& m) {
    constexpr std::uint32_t resume_pc = 0;
    [[maybe_unused]] const std::uint32_t entry_pr = c.pr;
    if (c.cycles >= c.next_event) { c.pc = 0x00100000u; deliver_irq(c, m); }
    // block 0x00100000 fp mode pr=0 sz=0
    c.cycles += 4;
}
"""
        request = replace(self.request, digest=fingerprint(generic, SITE.entry))
        for label in ("", "L_00100000:\n"):
            src = generic + fp.replace("    // block", label + "    // block")
            special = replace(request, fp0=True, digest=fingerprint(src, SITE.entry, fp0=True))
            out = bind(src, [special, request], strict=True)
            call = "    if (!(c.fpscr & (FPSCR_PR | FPSCR_SZ))) ::adapter::note(c, m);\n"
            self.assertIn("    }\n" + self.call + "L_00100000:", out)
            self.assertIn("deliver_irq(c, m); }\n" + call + label + "    // block", out)
            self.assertEqual(out.replace(self.call, "").replace(call, ""), src)

    def test_observe_once_before_leaf_or_fragment_in_either_order(self):
        src = SOURCE.replace("setup();", "c.cycles += 8;")
        request = replace(self.request, digest=fingerprint(src, SITE.entry))
        fragment = replace(SITE, digest=request.digest)
        for site in (timed_leaf(src, "blocks"), fragment, replace(fragment, start=SITE.entry),
                     replace(fragment, start=SITE.entry, timing="blocks")):
            with self.subTest(site=site):
                out = bind(src, [site, request], strict=True)
                self.assertEqual(out, bind(src, [request, site], strict=True))
                self.assertEqual(out.count("::adapter::note"), 1)
                self.assertLess(out.index(self.call), out.index("::adapter::emit"))
                self.assertEqual(out.replace(self.call, ""), bind(src, [site], strict=True))

    def test_duplicate_and_invalid_requests(self):
        with self.assertRaisesRegex(ValueError, "duplicate"):
            bind(SOURCE, [self.request, SITE, replace(self.request, handler="other")])
        for request in (replace(self.request, handler="note();"), replace(self.request, digest=""),
                        replace(self.request, fp0=True)):
            with self.subTest(request=request), self.assertRaises(ValueError):
                bind(SOURCE, [request], strict=True)
            with self.assertWarnsRegex(UserWarning, "kept on AOT"):
                self.assertEqual(bind(SOURCE, [SITE, request]), bind(SOURCE, [SITE]))

    def test_changed_or_unsupported_entry(self):
        changed = SOURCE.replace("finish();", "changed();")
        with self.assertRaisesRegex(ValueError, "unverified"):
            bind(changed, [self.request], strict=True)
        for src in (SOURCE.replace("deliver_irq", "other"),
                    SOURCE.replace("if (resume_pc)", "if (!resume_pc)"),
                    SOURCE.replace("L_00100000:", "L_00100002:\nL_00100000:"),
                    SOURCE.replace("L_00100000:", "    setup();\nL_00100000:"),
                    SOURCE.replace("setup();", "trace_return(c, m, 0);")):
            request = replace(self.request, digest=fingerprint(src, SITE.entry))
            with self.subTest(src=src), self.assertRaises(ValueError):
                bind(src, [request], strict=True)
            with self.assertWarnsRegex(UserWarning, "kept on AOT"):
                self.assertEqual(bind(src, [request]), src)


def with_draw_callees(src):
    children = []
    for i in range(6):
        entry = SITE.entry + (i+1)*0x100
        body = timed_source(f"    c.cycles += {i+1};\n" * (9 if i == 5 else 1))
        src += body.replace("00100000", f"{entry:08x}")
        children.append((entry, fingerprint(src, entry)))
    return src, DrawCallees(*children)


def draw3d_source(parent_count=24, child_count=11):
    def charges(count, branches):
        lines = []
        for i in range(count):
            charge = f"c.cycles += {i+1};"
            if i in branches:
                charge = f"if ({branches[i]}) {{ {charge} goto L_00100004; }}"
            lines.append("    " + charge)
        return "\n".join(lines)

    call = """    {
        c.pc = 0x00100010u; fn_00100800(c, m);
    }
    // 0x00100014: shll r0
    c.t = c.r[0] >> 31; c.r[0] <<= 1;
"""
    src = timed_source(call.replace("    //", "L_00100014:;\n    //"))
    src += """static void fn_00100000__fp0(Ctx& c, Memory& m) {
    if (c.cycles >= c.next_event) deliver_irq(c, m);
    // block 0x00100000 fp mode pr=0 sz=0
""" + call + charges(parent_count, dict.fromkeys((2, 4, 10, 15), "c.t")) + "\n}\n"
    src += """static void fn_00100800__fp0(Ctx& c, Memory& m) {
    // block 0x00100800 fp mode pr=0 sz=0
""" + charges(child_count, {2: "c.t", child_count - 3: "!c.t"}) + "\n}\n"
    src, calls = with_draw_callees(src)
    projection = ProjectionCallee(0x100800, fingerprint(src, 0x100800, fp0=True),
                                  "adapter::observe", fingerprint(src, SITE.entry))
    return src, replace(timed_leaf(src, "draw3d", fp0=True), draw_callees=calls,
                        projection=projection)


class TestTiming(unittest.TestCase):
    def test_compound_draw_requires_reviewed_callers_and_callees(self):
        src, calls = with_draw_callees(timed_source("    c.cycles += 8;"))
        site = replace(timed_leaf(src, "blocks"), draw_callees=calls)
        result = bind(src, [site], strict=True)
        self.assertIn("6u, 6u}, 1u, 2u, 3u, 4u, 5u};", result)
        self.assertIn("adapter::emit(c, m, sdk_path, sdk_calls)", result)
        changed = src.replace("+= 4;", "+= 7;")
        with self.assertWarnsRegex(UserWarning, "unverified"):
            self.assertEqual(bind(changed, [site]), changed)
        wrong = replace(site.draw_callees, color=calls.solid)
        with self.assertRaisesRegex(ValueError, "callee timing"):
            bind(src, [replace(site, draw_callees=wrong)], strict=True)

    def test_draw3d_preserves_parent_groups_and_both_return_observers(self):
        for parent, child in ((24, 11), (24, 9), (25, 11)):
            src, site = draw3d_source(parent, child)
            for nl in ("\n", "\r\n"):
                result = bind(src.replace("\n", nl), [site], strict=True)
                self.assertIn("sdk_path{1u, 2u + 4u, 5u + 8u, 6u, 7u, 9u, 10u + 11u + 14u, "
                              "15u, 16u, 17u + 18u + 19u, 20u + 21u + 22u, 23u, 24u}", result)
                costs = ", ".join(f"{i+1}u" for i in range(child))
                self.assertIn(f"sdk_projection{{{costs}}}", result)
                self.assertEqual(result.count("adapter::emit(c, m, sdk_path, sdk_calls, sdk_projection)"), 1)
                observe = f"    ::adapter::observe(c, m);{nl}"
                self.assertEqual(result.count(observe), 2)
                self.assertEqual(result.count(observe + "    // 0x00100014: shll r0"), 2)
                self.assertIn("L_00100014:;" + nl + observe, result)

    def test_draw3d_rejects_partial_or_ambiguous_bindings_atomically(self):
        src, site = draw3d_source()
        for bad in (replace(site, draw_callees=None), replace(site, projection=None),
                    replace(site, timing="blocks"),
                    replace(site, projection=replace(site.projection, after="wrong();")),
                    replace(site, projection=replace(site.projection, digest="stale")),
                    replace(site, projection=replace(site.projection, resume_digest="stale"))):
            with self.assertWarnsRegex(UserWarning, "kept on AOT"):
                self.assertEqual(bind(src, [bad]), src)
        for args in ((23, 11), (26, 11), (24, 10)):
            changed, bad = draw3d_source(*args)
            with self.assertRaisesRegex(ValueError, "timing"):
                bind(changed, [bad], strict=True)
        for old, new in (("L_00100014:;", "L_00100018:;"),
                         ("fn_00100800(c, m);", "fn_00100802(c, m);")):
            changed = src.replace(old, new, 1)
            reviewed = replace(site.projection, resume_digest=fingerprint(changed, SITE.entry))
            with self.assertRaisesRegex(ValueError, "projection"):
                bind(changed, [replace(site, projection=reviewed)], strict=True)

    def test_leaf_only_on_normal_entry(self):
        src = timed_source("    c.cycles += 7;")
        result = bind(src, [timed_leaf(src)], strict=True)
        self.assertIn("if (!resume_pc) {", result)
        self.assertIn("static constexpr ::dream::native::timing::Path sdk_path{7u};", result)
        self.assertIn("if (::adapter::emit(c, m, sdk_path)) return;", result)
        self.assertLess(result.index("deliver_irq"), result.index("sdk_path"))
        self.assertLess(result.index("sdk_path"), result.index("L_00100000:"))

    def test_specialized_leaf_is_a_distinct_body_without_an_entry_label(self):
        fp = """static void fn_00100000__fp0(Ctx& c, Memory& m) {
    if (c.cycles >= c.next_event) deliver_irq(c, m);
    // block 0x00100000 fp mode pr=0 sz=0
    c.cycles += 4;
}
"""
        src = timed_source("    c.cycles += 6;") + fp
        generic = timed_leaf(src)
        special = timed_leaf(src, fp0=True)
        result = bind(src, [special, generic], strict=True)
        self.assertIn("if (!(c.fpscr & (FPSCR_PR | FPSCR_SZ)))", result)
        self.assertLess(result.index("sdk_path{6u}"), result.index("__fp0"))
        self.assertLess(result.rindex("deliver_irq"), result.index("sdk_path{4u}"))
        self.assertLess(result.index("sdk_path{4u}"), result.index("// block"))
        with self.assertRaisesRegex(ValueError, "unverified"):
            bind(src, [replace(generic, fp0=True)], strict=True)

    def test_dynamic_costs_use_only_the_emitted_mode_tests(self):
        expr = "((c.fpscr & FPSCR_PR) ? ((c.fpscr & FPSCR_SZ) ? 9 : 7) : 5)"
        src = timed_source(f"    c.cycles += {expr};")
        result = bind(src, [timed_leaf(src)], strict=True)
        self.assertIn("const ::dream::native::timing::Path sdk_path{"
                      "((c.fpscr & FPSCR_PR) ? ((c.fpscr & FPSCR_SZ) ? 9u : 7u) : 5u)};", result)
        for edit in ("    c.fpscr ^= FPSCR_SZ;", "    // 0x00100000: fschg"):
            changed = timed_source(f"{edit}\n    c.cycles += {expr};")
            with self.assertRaisesRegex(ValueError, "ambiguous"):
                bind(changed, [timed_leaf(changed)], strict=True)

    def test_invalid_charges_are_never_injected(self):
        for body in ("", "c.cycles += 0;", "c.cycles += callback();",
                     "c.cycles += 1;\n    ++c.cycles;", "c.cycles += 3;\n    c.cycles = 5;",
                     "c.cycles += ((c.fpscr & FPSCR_PR) ? ((c.fpscr & FPSCR_PR) ? 1 : 2) : 3);",
                     "c.cycles += 3;\n" * 17):
            src = timed_source(body)
            with self.subTest(body=body), self.assertWarnsRegex(UserWarning, "kept on AOT"):
                self.assertEqual(bind(src, [timed_leaf(src, "blocks")]), src)

    def test_strip_preserves_the_backedge_and_reserves_the_final_charge(self):
        src = SOURCE.replace("if (more()) goto L_00100004;", """c.cycles += 8;
    if (c.t) { c.cycles += 1; goto L_00100006; }
    c.cycles += 9;
    if (c.cycles >= c.next_event) deliver_irq(c, m);
    goto L_00100004;
L_00100006:""").replace("finish();", "c.cycles += 14;")
        site = replace(SITE, digest=fingerprint(src, SITE.entry), timing="strip")
        result = bind(src, [site], strict=True)
        self.assertIn("sdk_path{8u, 1u, 9u, 14u}", result)
        self.assertLess(result.index("sdk_path"), result.index("L_00100004:"))
        self.assertLess(result.index("native_tail_00100000_00100008:;"), result.index("+= 14"))
        for edit in (src.replace("(c.t)", "(!c.t)"), src.replace("+= 14;", "= 14;")):
            with self.assertRaises(ValueError):
                bind(edit, [replace(site, digest=fingerprint(edit, SITE.entry))], strict=True)

    def test_reserve_can_exclude_the_only_charge(self):
        src = SOURCE.replace("finish();", "c.cycles += 13;")
        site = replace(SITE, digest=fingerprint(src, SITE.entry), timing="reserve")
        self.assertIn("sdk_path{13u}", bind(src, [site], strict=True))

    def test_flag_and_command_exclude_the_error_paths(self):
        header = """    c.cycles += 8;
    if (!c.t) { c.cycles += 1; goto L_00100004; }
    c.cycles += 2;
L_00100004:
    c.cycles += 7;"""
        src = timed_source(header + "\n    c.cycles += 10;")
        result = bind(src, [timed_leaf(src, "flag")], strict=True)
        self.assertIn("sdk_path{8u + 1u, 10u}", result)
        self.assertIn("sdk_path{8u, 1u, 2u, 7u, 10u}",
                      bind(src, [timed_leaf(src, "blocks")], strict=True))
        src = timed_source(header + """
    const bool taken = !c.t;
    if (taken) { c.cycles += 1; }
    c.cycles += 2;
    c.cycles += 4;
    const bool taken = !c.t;
    if (taken) { c.cycles += 1; }
    c.cycles += 3;
    // 0x00100008: tail
    c.cycles += 5;""")
        site = replace(SITE, start=SITE.entry, digest=fingerprint(src, SITE.entry), timing="command")
        result = bind(src, [site], strict=True)
        self.assertIn("sdk_path{8u + 1u, 7u + 1u, 4u, 1u, 3u, 5u}", result)


class TestShcCopy(unittest.TestCase):
    @staticmethod
    def example(odd):
        pc = 0x0010000c if odd else 0x00100000
        costs = [8] + [2] * 15 + [1, 3]
        source = (f"static void fn_{pc:08x}__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) {{\n"
                  "    if (c.cycles >= c.next_event) deliver_irq(c, m);\n"
                  f"    if (resume_pc) goto L_{pc:08x};\n"
                  f"L_{pc:08x}:\n"
                  "    c.r[15] -= 4; m.write32(c.r[15], c.r[3]);\n"
                  "    c.r[3] = 0x00100060u;\n"
                  "    c.r[3] = m.read32(c.r[3] + c.r[0]);\n"
                  f"    c.r[{3 if odd else 0}] = m.read32(c.r[2] + c.r[0]);\n"
                  + "".join(f"    c.cycles += {n};\n" for n in costs) + "}\n")
        return source, ShcCopy(pc, fingerprint(source, pc), 0x100060, odd)

    def test_only_on_normal_entry(self):
        for odd in (False, True):
            src, site = self.example(odd)
            out = bind(src, [site], strict=True)
            hook = ("    if (!resume_pc && ::dream::native::try_movstr(c, m, "
                    f"0x00100060u, {str(odd).lower()})) return;\n")
            self.assertIn(hook + f"L_{site.entry:08x}:", out)
            self.assertEqual(out.replace(hook, ""), src)

    def test_reject_wrong_table_parity_setup_cost_or_fingerprint(self):
        src, site = self.example(False)
        for edit in (replace(site, table=site.table + 4), replace(site, odd=True),
                     replace(site, digest="0" * 64)):
            with self.assertRaises(ValueError):
                bind(src, [edit], strict=True)
        for before, after in (("+= 8;", "+= 7;"), ("c.r[0] = m.", "c.r[3] = m.")):
            changed = src.replace(before, after)
            revised = replace(site, digest=fingerprint(changed, site.entry))
            with self.assertWarns(UserWarning):
                self.assertEqual(bind(changed, [revised]), changed)


if __name__ == "__main__":
    unittest.main()
