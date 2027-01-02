"""Inject optional 60 FPS timing hooks into translated MS6 code."""

import bisect
import re

import action_timing
import event_timing
import feedback_timing
import flight_timing
import private_timing
import random_timing
import repeat_timing
import stack_accel
import task_timing


def _replace_once(source: str, target: str, replacement: str, label: str) -> str:
    count = source.count(target)
    if count != 1:
        raise ValueError(f"p2_60fps: expected 1 anchor for {label}, found {count}")
    return source.replace(target, replacement, 1)


def _insert_after(source: str, anchor: str, code: str, label: str) -> str:
    return _replace_once(source, anchor, anchor + code, label)


def _insert_before(source: str, anchor: str, code: str, label: str) -> str:
    return _replace_once(source, anchor, code + anchor, label)


def _fixed_background_scroll(source: str, ns: str) -> str:
    # Both the specialized and resumable forms update the horizontal layer
    # accumulator. Scale only the single precision addend, leaving FR3 intact.
    marker = "    // 0x8c068762: fadd fr3,fr1\n"
    single = "c.fr[1] = fp::add(c.fr[1], c.fr[3]);"
    adjusted = f"c.fr[1] = fp::add(c.fr[1], {ns}background_scroll_dx(m, c.fr[3]));"
    branch = "if (c.fpscr & FPSCR_PR) { set_dr(c, 0, fp::add(get_dr(c, 0), get_dr(c, 2))); } else { "
    for prefix in ("", branch):
        anchor = marker + "    " + prefix + single
        source = _replace_once(source, anchor, marker + "    " + prefix + adjusted,
                               "fixed_background_scroll")
    return source


def _motion_waits(source: str, ns: str) -> str:
    """Reconcile the previous motion WAIT before the VM fetches the next opcode."""
    source = _insert_before(
        source, "    // 0x8c078f30: mov.l r8,@-r15\n",
        f"    {ns}before_motion_vm(m, c.r[4], c.r[5]);\n", "motion_vm_enter")
    return _insert_before(
        source, "    // 0x8c079066: mov.l @(16,r15),r3\n",
        f"    {ns}after_motion_wait(m, c.r[15]);\n", "motion_wait_result")


def _object_sweeps(source: str, ns: str) -> str:
    """Predict object contacts at the actual step length, before adding support motion."""
    source = _insert_before(
        source, "    // 0x8c0b2d20: mov.l @(44,r15),r3\n",
        f"    {ns}preview_object_sweep(m, c.r[15]);\n", "object_sweep_start")
    # The translator also emits the tail in functions entered midway through
    # the box loop. A resumed contact must finish exactly like a normal call.
    tail = "    // 0x8c0b3156: mov.l @(44,r15),r3\n"
    if not source.count(tail) or source.count(tail) != source.count("    // 0x8c0b3156:"):
        raise ValueError("p2_60fps: unexpected object sweep exit")
    return source.replace(tail, f"    {ns}finish_object_sweep(m, c.r[15]);\n" + tail)


def _compound_sweeps(source: str, ns: str) -> str:
    """Scale only velocity terms of the compound ground solver, before geometry is added."""
    # Both contact predictions must see the same remainder. Only the third
    # pair actually moves the body. Later reads for the collision response
    # need the full velocity, just like the original 30 Hz simulation.
    for pc, off, src, dst, commit in (
        (0x8C075A16, 8, 2, 3, False), (0x8C075A24, 12, 3, 3, False),
        (0x8C075FBA, 8, 2, 3, False), (0x8C075FC8, 12, 3, 3, False),
        (0x8C0762B8, 8, 2, 1, True), (0x8C0762C2, 12, 2, 1, True),
    ):
        anchor = f"    // {pc:#x}: mov.l @({off},r{src}),r{dst}\n"
        read = f"m.read32(c.r[{src}] + {off}u)"
        scaled = (f"{ns}compound_velocity(m, c.r[{src}], {(off - 8) // 4}u, "
                  f"{read}, {str(commit).lower()})")
        source = _replace_once(source, anchor + f"    c.r[{dst}] = {read};\n",
                               anchor + f"    c.r[{dst}] = {scaled};\n", f"ground_{pc:x}")
    return source


def _motion_distances(source: str, ns: str) -> str:
    """Recognize distance writes by data flow, independent of task and stage IDs."""
    edits = []
    # A camera-relative target controller predicts a crossing with pos + velocity,
    # then writes (target - world + camera) on the crossing branch. Match both
    # halves, otherwise a partial match would change the landing frame.
    clip = re.compile(
        r"    c\.r\[2\] = m\.read32\(c\.r\[2\] \+ (20|24)u\);\n"
        r"    // [^\n]+\n    c\.r\[0\] -= c\.r\[2\];\n"
        r"    // [^\n]+\n    c\.r\[2\] = 0x8c3f56b([04])u;\n"
        r"    // [^\n]+\n    c\.r\[1\] = m\.read32\(c\.r\[2\]\);\n"
        r"    // [^\n]+\n    c\.r\[0\] \+= c\.r\[1\];\n"
        r"    // (0x8c[0-9a-f]+): [^\n]+\n    m\.write32\(c\.r\[3\] \+ (8|12)u, c\.r\[0\]\);\n"
    )
    for hit in clip.finditer(source):
        world, camera, pc, offset = hit.groups()
        axis = int(camera) // 4
        if int(world) != 20 + 4 * axis or int(offset) != 8 + 4 * axis:
            raise ValueError(f"mixed target axes at {pc}")
        add_pc = int(pc, 16) - 0x2e
        add = "    c.r[1] += c.r[3];\n"
        prediction = (f"    c.r[3] = m.read32(c.r[2] + {offset}u);\n"
                      f"    // {add_pc:#x}: add r3,r1\n" + add)
        start = source.rfind(prediction, max(0, hit.start() - 2800), hit.start())
        if start < 0:
            raise ValueError(f"missing target velocity prediction for {pc}")
        end = start + len(prediction)
        edits.append((end - len(add), end,
                      f"    c.r[1] += {ns}preview_motion(c.r[2], {axis}u, c.r[3]);\n"))
        edits.append((hit.end(), hit.end(),
                      f"    {ns}mark_distance(c.r[3], {axis}u, c.r[0]);\n"))
    if len(edits) != 16:
        raise ValueError(f"expected 8 target clamp pairs, got {len(edits) // 2}")

    # One-shot placement: literal Q16 distance, move, update world position,
    # then clear velocities within the same task callback.
    placement = re.compile(
        r"    c\.r\[1\] = 0x[0-9a-f]{4}0000u;\n"
        r"    // [^\n]+\n    m\.write32\(c\.r\[([23])\] \+ 12u, c\.r\[1\]\);\n"
    )
    for hit in placement.finditer(source):
        tail = source[hit.end():hit.end() + 6500].split("static void fn_", 1)[0]
        move = tail.find("fn_8c06d1fe(c, m);")
        update = tail.find("fn_8c06d0d4(c, m);")
        reset = tail.find("fn_8c06284c(c, m);")
        if 0 <= move < 500 and move < update < move + 650 and update < reset:
            edits.append((hit.end(), hit.end(),
                          f"    {ns}mark_distance(c.r[{hit[1]}], 1u, c.r[1]);\n"))
    if len(edits) != 20:
        raise ValueError(f"expected 4 single-step placements, got {len(edits) - 16}")
    parts = []
    previous = 0
    for start, end, replacement in sorted(edits):
        parts.extend((source[previous:start], replacement))
        previous = end
    parts.append(source[previous:])
    return "".join(parts)


def apply(source: str) -> str:
    ns = "::dream::mslug6::p2::"
    # Preserve pending sprite references before the guest reuses the upload bank.
    source = _insert_before(source, "    // 0x8c05b538: jsr @r3\n",
                            f"    if ({ns}enabled()) {ns}begin_texture_prepare(m);\n", "texture_prepare")
    source = task_timing.apply(source, ns)
    source = private_timing.apply(source, ns)
    source = repeat_timing.apply(source, ns)
    source = event_timing.apply(source, ns)
    source = flight_timing.apply(source, ns)
    source = action_timing.apply(source, ns)
    source, random_dispatch = random_timing.apply(source, ns)
    # The shared RGB transition is polled by tasks as a completion fence.
    # Hold both its time and color increments, but still publish RGB each pass.
    source = _insert_before(
        source, "    // 0x8c060dee: bt 0x8c060e90\n",
        f"    if (!c.t && {ns}hold_fade_step()) c.t = true;\n",
        "global_fade_clock")
    source = _insert_before(
        source,
        "    // 0x8c05f3cc: jsr @r1\n",
        f"{random_dispatch}"
        f"    if ({ns}combat_active()) c.r[1] = {ns}action_dispatch(c.r[4], c.r[1]);\n",
        "deferred_action_dispatch",
    )
    source = _insert_before(source, "    // 0x8c05f3d0: mov.l 0x8c05f3f8,r1\n",
                            f"    if ({ns}enabled()) {ns}end_actor_step(c, m, fn_8c0cfcd8, fn_8c0b2450);\n", "actor_return")
    source = _replace_once(
        source,
        "void fn_8c0b2450(Ctx& c, Memory& m) { fn_8c0b2450__resume(c, m, 0); }",
        "void fn_8c0b2450(Ctx& c, Memory& m) {\n"
        f"    if ({ns}enabled()) {ns}remember_actor_contact(c.r[4]);\n"
        "    fn_8c0b2450__resume(c, m, 0);\n"
        "}",
        "actor_hurt_registration",
    )
    for pc, reg in (("8c05eb2a", 2), ("8c079738", 3)):
        source = _insert_before(source, f"    // 0x{pc}: jsr @r{reg}\n",
                                f"    if ({ns}enabled()) {ns}remember_actor_draw(c, m);\n",
                                "actor_sprite_" + pc)

    # 1. Wait target in fn_8c05b364
    source = _insert_after(
        source,
        "L_8c05b396:\n    // block 0x8c05b396 fp mode pr=? sz=?\n",
        f"    if ({ns}enabled()) {ns}on_wait_target(c, m);\n",
        "wait_target_override",
    )

    # 2. Step counter 0x8C386946 and live secondary counter *(r2 + 8) in fn_8c05b748,
    #    plus reset sync in fn_8c05ba04.
    source = _insert_after(
        source,
        "    // 0x8c05b98a: mov.w r0,@(8,r2)\n    m.write16(c.r[2] + 8u, static_cast<std::uint16_t>(c.r[0]));\n",
        f"    if ({ns}track_task_steps()) {ns}on_logic_step_after_tick(c, m);\n",
        "logic_step_tick_gate",
    )
    source = _replace_once(
        source,
        "void fn_8c05ba04(Ctx& c, Memory& m) { fn_8c05ba04__resume(c, m, 0); }",
        (
            "void fn_8c05ba04(Ctx& c, Memory& m) {\n"
            "    fn_8c05ba04__resume(c, m, 0);\n"
            f"    if ({ns}combat_active()) {ns}on_logic_tick_reset();\n"
            "}"
        ),
        "wrap_fn_8c05ba04_reset",
    )

    # 2a. Stage 2 unified 1INT logic-clock edge gates for ALL 14 periodic (0x8C386946 & mask) == 0
    #     event-trigger branches (and fn_8c152396 periodic steering/RNG helper). Level-sensitive
    #     wave/BG/blink/frame-index/self-gating/VRAM-bank readers remain ungated.
    periodic_bf_sites = [
        ("0x8c093d8e", "L_8c093e20", 7,  "fn_8c093d70_laser_spark"),
        ("0x8c0c6602", "L_8c0c6624", 7,  "fn_8c0c65e0_periodic_fx"),
        ("0x8c0ddc2e", "L_8c0ddc74", 11, "fn_8c0ddc20_state_toggle"),
        ("0x8c1272de", "L_8c1272fe", 21, "fn_8c1272c0_xor_toggle"),
        ("0x8c1350c6", "L_8c1350d2", 11, "fn_8c135088_dec_w42"),
        ("0x8c138272", "L_8c138282", 17, "fn_8c138258_add_w42"),
        ("0x8c1396a6", "L_8c1396ee", 7,  "fn_8c13965c_rot_w43"),
        ("0x8c13b7d8", "L_8c13b81c", 15, "fn_8c13b7c2_spawn_fx"),
        ("0x8c148aee", "L_8c148b00", 21, "fn_8c148ad0_periodic_update"),
        ("0x8c14b872", "L_8c14b8a0", 7,  "fn_8c14b85c_spawn_task"),
        ("0x8c14f0a2", "L_8c14f0d6", 8,  "fn_8c14eff8_spawn_task"),
        ("0x8c1509ee", "L_8c150a0c", 11, "fn_8c1509cc_spawn_smoke"),
        ("0x8c15203e", "L_8c15204e", 11, "fn_8c151f40_inc_t38"),
        ("0x8c16a31a", "L_8c16a326", 11, "fn_8c16a2e0_dec_w27"),
    ]
    for pc_hex, target_lbl, cyc, label in periodic_bf_sites:
        tgt_pc = "0x" + target_lbl[2:]
        anchor = (
            f"    // {pc_hex}: bf {tgt_pc}\n"
            f"    c.cycles += {cyc};\n"
            f"    if (!c.t) {{ c.cycles += 1; goto {target_lbl}; }}\n"
        )
        repl = (
            f"    // {pc_hex}: bf {tgt_pc}\n"
            f"    c.cycles += {cyc};\n"
            f"    if ({ns}combat_active() && c.t)\n"
            f"        c.t = {ns}periodic_event_allow({pc_hex}u, true, m);\n"
            f"    if (!c.t) {{ c.cycles += 1; goto {target_lbl}; }}\n"
        )
        source = _replace_once(source, anchor, repl, f"s2_periodic_{label}")

    source = _replace_once(
        source,
        "void fn_8c152396(Ctx& c, Memory& m) { fn_8c152396__resume(c, m, 0); }",
        (
            "void fn_8c152396(Ctx& c, Memory& m) {\n"
            f"    if ({ns}combat_active() && !{ns}periodic_helper_allow(0x8c152396u, m)) {{ c.r[0] = 0u; return; }}\n"
            "    fn_8c152396__resume(c, m, 0);\n"
            "}"
        ),
        "s2_wrap_fn_8c152396",
    )

    # 2b. Track allocations and slot recycling independently of the actor callback.
    source = _replace_once(
        source,
        "void ms6_create_task(Ctx& c, Memory& m) { ms6_create_task__resume(c, m, 0); }",
        (
            "void ms6_create_task(Ctx& c, Memory& m) {\n"
            f"    const bool p3_trk = {ns}track_task_steps();\n"
            "    ms6_create_task__resume(c, m, 0);\n"
            f"    if (p3_trk) {ns}on_task_create_post(c, m);\n"
            "}"
        ),
        "track_ms6_create_task",
    )
    source = _replace_once(
        source,
        "void fn_8c05f1b0(Ctx& c, Memory& m) { fn_8c05f1b0__resume(c, m, 0); }",
        (
            "void fn_8c05f1b0(Ctx& c, Memory& m) {\n"
            f"    if ({ns}track_task_steps()) {ns}on_task_destroy_pre(c, m);\n"
            "    fn_8c05f1b0__resume(c, m, 0);\n"
            "}"
        ),
        "track_fn_8c05f1b0",
    )

    # 2c. Stage 3A: Public constant-gravity entry fn_8c073ab0 (133 direct callers)
    source = _replace_once(
        source,
        "    // 0x8c073ac2: mov.l r1,@(12,r3)\n    m.write32(c.r[3] + 12u, c.r[1]);\n",
        (
            "    // 0x8c073ac2: mov.l r1,@(12,r3)\n"
            f"    if (!{ns}combat_active() || {ns}phys_73ab0_allow(m, m.read32(c.r[15]), c.r[3], c.r[1]))\n"
            "        m.write32(c.r[3] + 12u, c.r[1]);\n"
            "    else\n"
            "        c.r[1] = m.read32(c.r[3] + 12u);\n"
        ),
        "s3a_fn_8c073ab0_gravity",
    )

    # 2d. Stage 3B: Public mode-8 (task+0xAA == 8) gravity + >>5 approach in fn_8c0741b0
    source = _insert_after(
        source,
        "L_8c0741f0:\n    // block 0x8c0741f0 fp mode pr=? sz=?\n",
        (
            f"    if ({ns}combat_active() && {ns}phys_741b0_mode8_skip(m, m.read32(c.r[15] + 8u))) {{\n"
            "        goto L_8c074244;\n"
            "    }\n"
        ),
        "s3b_fn_8c0741b0_mode8_skip",
    )
    # 2e. Stage 3C/3D: Structural matcher for per-frame inline velocity acceleration / gravity / drag
    #     across the whole game (pos->vx / pos->vy read-modify-write via task+136):
    #     - kind 1 (Stage 3C-1): add with shad(-5) (65 sites, incl. fn_8c0e153c/17ac/1954)
    #     - kind 2 (Stage 3C-2): add with inline -0x5000 (18 sites alongside fn_8c073ab0)
    #     - kind 5 (Stage 3D-1): all other right-shift shad (shad(-4/-6/-7/-8/dyn), add & sub;
    #                            incl. player grenade fn_8c08ccc8, shells/molotov, drop shot, slugs)
    #     - kind 6 (Stage 3D-2): self-referencing shar (>>1/>>2/>>3) drag/approach (direct & spilled)
    #     - kind 7 (Stage 3D-3): all other constant gravity/accel (0 < |c| <= 0x20000, add & sub)
    #     - kind 8 (Stage 3D-4): struct/work-stored gravity/accel in per-frame loops (direct & spilled)
    #     Excludes stack r15, dedicated hooks (73ab0/7e992/13bc70/152b48/152c78), positive left-shifts
    #     (mov #15 in fn_8c0bff54/fn_8c1af6a4), one-shot spawns/bounces, and parent-velocity swaps.
    fn_starts = [
        (m.start(), m.group(1))
        for m in re.finditer(r"void (fn_[0-9a-f]+|ms6_\w+)__resume\([^\n]+\{", source)
    ]
    fn_start_pos = [x[0] for x in fn_starts]
    move_or_anim_fns = {
        "fn_8c073ad6", "fn_8c073c54", "fn_8c06d1fe", "fn_8c06d21c",
        "fn_8c072510", "fn_8c078f0e", "fn_8c0741b0",
    }
    fn_is_loop: dict[str, bool] = {}
    for i, (st, fname) in enumerate(fn_starts):
        ed = fn_starts[i + 1][0] if i + 1 < len(fn_starts) else len(source)
        body = source[st:ed]
        fn_is_loop[fname] = any((callee + "(c, m)") in body for callee in move_or_anim_fns)

    def _fn_at(pos: int) -> str:
        idx = bisect.bisect_right(fn_start_pos, pos) - 1
        return fn_starts[idx][1] if idx >= 0 else ""

    def _parse_const_s32(expr: str):
        cm = re.match(r"static_cast<std::uint32_t>\(\(?(-?\d+)\)?\)$", expr)
        if cm:
            return int(cm.group(1))
        cm = re.match(r"0x([0-9a-f]+)u$", expr)
        if cm:
            v = int(cm.group(1), 16)
            return v - 0x100000000 if v >= 0x80000000 else v
        return None

    dedicated_pcs = {
        "0x8c073ac2",  # fn_8c073ab0 (Stage 3A)
        "0x8c07e9d8",  # fn_8c07e992 player air gravity (dedicated)
        "0x8c07ea48",  # fn_8c07e992 player air vx steering (dedicated)
        "0x8c13bd68",  # fn_8c13bc70 (Stage 3C-3)
        "0x8c152b78", "0x8c152b94", "0x8c152ca8", "0x8c152cc4",  # fn_8c152b48/c78 (Stage 3C-4)
    }
    exclude_pcs = {
        "0x8c099658",  # fn_8c0995f4: init parent->vy >> 1 inherit
        "0x8c0b7630",  # fn_8c0b75ec: helper
        "0x8c09a32c", "0x8c09a340",  # fn_8c09a1e4: spawn parent->pos->vx/vy inherit
        "0x8c12498c", "0x8c12499c", "0x8c1249b2", "0x8c1249da",  # fn_8c124930: parent-vel delta swap
        "0x8c1aeb74", "0x8c1aeb84", "0x8c1aeb9a", "0x8c1aebc2",  # fn_8c1aeb18: parent-vel delta swap
    }

    rmw_re = re.compile(
        r"(    // (0x[0-9a-f]+): mov\.l @\((8|12),r(\d+)\),r(\d+)\n"
        r"[^\n]+\n"
        r"    // (0x[0-9a-f]+): (add|sub) r(\d+),r\5\n"
        r"[^\n]+\n"
        r"    // (0x[0-9a-f]+): mov\.l r\5,@\(\3,r\4\)\n)"
        r"(    m\.write32\(c\.r\[\4\] \+ \3u, c\.r\[\5\]\);\n)"
    )
    kind_cnt = {1: 0, 2: 0, 5: 0, 6: 0, 7: 0, 8: 0}
    out_chunks = []
    last_pos = 0
    for rm in rmw_re.finditer(source):
        rpos = int(rm.group(4))
        wr_pc = rm.group(9)
        if rpos == 15 or wr_pc in dedicated_pcs or wr_pc in exclude_pcs:
            continue
        pre = source[max(0, rm.start() - 1100):rm.start()]
        has_136 = ("static_cast<std::uint32_t>(136)" in pre) or ("mov #136" in pre)
        if not has_136:
            continue
        op = rm.group(7)
        rsrc = rm.group(8)
        off = int(rm.group(3))
        win = pre[-550:]
        is_loop = fn_is_loop.get(_fn_at(rm.start()), False)
        kind = 0
        if op == "add" and "(-5))" in pre[-650:] and "shad(" in pre[-550:]:
            kind = 1
        elif op == "add" and "(-20480))" in pre[-450:]:
            kind = 2
        elif "shad(" in win:
            sm = list(re.finditer(r"shad\(c\.r\[\d+\], c\.r\[(\d+)\]\)", win))
            sreg = sm[-1].group(1)
            subw = win[max(0, sm[-1].start() - 260):sm[-1].start()]
            pos_imm = re.findall(rf"c\.r\[{sreg}\] = static_cast<std::uint32_t>\((\d+)\);", subw)
            if not pos_imm:
                kind = 5
        elif re.search(r"// 0x[0-9a-f]+: shar r\d+", win[-300:]):
            n_shar = len(re.findall(r"// 0x[0-9a-f]+: shar r\d+", win[-260:]))
            if n_shar >= 2:
                kind = 6
            else:
                shar_pos = win.rfind(": shar r")
                before_shar = pre[-750:len(pre) - len(win) + shar_pos]
                if re.search(rf"mov\.l @\({off},r(?:[0-9]|1[0-4])\)", before_shar):
                    kind = 6
        else:
            writes = list(re.finditer(rf"// (0x[0-9a-f]+): ([^\n]+)\n    c\.r\[{rsrc}\] = ([^\n;]+);", win[-450:]))
            if writes:
                expr = writes[-1].group(3)
                cval = _parse_const_s32(expr)
                if cval is not None and 0 < abs(cval) <= 0x20000:
                    kind = 7
                elif is_loop and "m.read32(" in expr and "c.r[15]" not in expr:
                    if pre[-350:].count("static_cast<std::uint32_t>(136)") < 2:
                        kind = 8
                elif is_loop and "m.read32(c.r[15]" in expr:
                    slot = expr[len("m.read32("):-1]
                    sw = list(re.finditer(rf"m\.write32\({re.escape(slot)}, ([^\n;]+)\);", pre[-800:]))
                    if sw:
                        s_pre = pre[-800:][max(0, sw[-1].start() - 320):sw[-1].start()]
                        if ("shar " in s_pre and s_pre.count(": shar ") >= 2) or ("shad(" in s_pre and "(-" in s_pre):
                            kind = 6
                        elif re.search(r"mov\.l @r15,r\d+\n[^\n]+\n    // 0x[0-9a-f]+: mov\.l @\(\d+,r\d+\),r\d+\n", s_pre):
                            kind = 8
        if kind == 0:
            continue
        kind_cnt[kind] += 1
        rval = int(rm.group(5))
        out_chunks.append(source[last_pos:rm.start()])
        out_chunks.append(rm.group(1))
        out_chunks.append(
            f"    if (!{ns}combat_active() || "
            f"{ns}phys_inline_accel_allow(m, {wr_pc}u, {kind}u, {off}u, c.r[{rpos}], c.r[{rval}]))\n"
            f"        m.write32(c.r[{rpos}] + {off}u, c.r[{rval}]);\n"
            f"    else\n"
            f"        c.r[{rval}] = m.read32(c.r[{rpos}] + {off}u);\n"
        )
        last_pos = rm.end()
    out_chunks.append(source[last_pos:])
    source = "".join(out_chunks)
    if (
        kind_cnt[1] != 65
        or kind_cnt[2] != 18
        or kind_cnt[5] != 124
        or kind_cnt[6] != 105
        or kind_cnt[7] != 51
        or kind_cnt[8] != 102
    ):
        raise ValueError(
            f"p2_60fps: Stage 3C/3D structural matcher counts mismatch: {kind_cnt}"
        )

    source = stack_accel.apply(source, ns)
    source = feedback_timing.apply(source, ns)

    # 2f. Stage 3C-3: Private-parameter bomb accel in fn_8c13bc70 (0x8c13bd68 / 0x8c13bd84)
    source = _replace_once(
        source,
        "    // 0x8c13bd68: mov.l r1,@(12,r3)\n    m.write32(c.r[3] + 12u, c.r[1]);\n",
        (
            "    // 0x8c13bd68: mov.l r1,@(12,r3)\n"
            f"    if (!{ns}combat_active() || {ns}phys_inline_accel_allow(m, 0x8c13bd68u, 3u, 12u, c.r[3], c.r[1]))\n"
            "        m.write32(c.r[3] + 12u, c.r[1]);\n"
            "    else\n"
            "        c.r[1] = m.read32(c.r[3] + 12u);\n"
        ),
        "s3c_fn_8c13bc70_vy",
    )
    source = _replace_once(
        source,
        "    // 0x8c13bd84: mov.l r2,@(24,r1)\n    m.write32(c.r[1] + 24u, c.r[2]);\n",
        (
            "    // 0x8c13bd84: mov.l r2,@(24,r1)\n"
            f"    if (!{ns}combat_active() || {ns}phys_inline_accel_allow(m, 0x8c13bd84u, 3u, 24u, 0u, c.r[2]))\n"
            "        m.write32(c.r[1] + 24u, c.r[2]);\n"
            "    else\n"
            "        c.r[2] = m.read32(c.r[1] + 24u);\n"
        ),
        "s3c_fn_8c13bc70_w24",
    )

    # 2g. Stage 3C-4: Post-move acceleration + lifetime in fn_8c152b48 & fn_8c152c78
    #     (both half-steps move at the step's velocity; accel & work+4-- run ONLY on substep 1).
    for wr_pc, off, lbl in [
        ("0x8c152b78", 8,  "fn_8c152b48_vx"),
        ("0x8c152b94", 12, "fn_8c152b48_vy"),
        ("0x8c152ca8", 8,  "fn_8c152c78_vx"),
        ("0x8c152cc4", 12, "fn_8c152c78_vy"),
    ]:
        source = _replace_once(
            source,
            f"    // {wr_pc}: mov.l r1,@({off},r2)\n    m.write32(c.r[2] + {off}u, c.r[1]);\n",
            (
                f"    // {wr_pc}: mov.l r1,@({off},r2)\n"
                f"    if (!{ns}combat_active() || {ns}phys_inline_accel_allow(m, {wr_pc}u, 4u, {off}u, c.r[2], c.r[1]))\n"
                f"        m.write32(c.r[2] + {off}u, c.r[1]);\n"
                "    else\n"
                f"        c.r[1] = m.read32(c.r[2] + {off}u);\n"
            ),
            f"s3c_{lbl}",
        )
    for dec_pc, lbl in [("0x8c152bec", "fn_8c152b48_life"), ("0x8c152d1c", "fn_8c152c78_life")]:
        source = _replace_once(
            source,
            f"    // {dec_pc}: add #-1,r0\n    c.r[0] += static_cast<std::uint32_t>((-1));\n",
            (
                f"    // {dec_pc}: add #-1,r0\n"
                f"    if (!{ns}combat_active() || {ns}phys_post_lifetime_allow(m, {dec_pc}u, m.read32(c.r[15] + 8u)))\n"
                "        c.r[0] += static_cast<std::uint32_t>((-1));\n"
            ),
            f"s3c_{lbl}",
        )

    # 2h. Stage 3D-5: Grenade bounce immediate post-step alignment + spin-speed decay & smooth
    #     60 Hz spin-angle advance (fn_8c08cf30 player grenade + enemy grenade twins fn_8c15e2a2,
    #     fn_8c17d2fe). Spin speed directly drives horizontal bounce rolling kick on floor contact!
    source = _insert_after(
        source,
        "    // 0x8c08d0e6: mov.l r1,@(12,r3)\n    m.write32(c.r[3] + 12u, c.r[1]);\n",
        f"    if ({ns}combat_active()) {ns}phys_force_post_substep1(m, m.read32(c.r[15] + 36u));\n",
        "s3d_grenade_bounce_substep1",
    )
    source = _replace_once(
        source,
        "    // 0x8c08d128: sub r2,r0\n    c.r[0] -= c.r[2];\n",
        (
            "    // 0x8c08d128: sub r2,r0\n"
            f"    if (!{ns}combat_active() || {ns}phys_post_step_allow(m, m.read32(c.r[15] + 36u)))\n"
            "        c.r[0] -= c.r[2];\n"
        ),
        "s3d_grenade_spin_decay",
    )
    source = _replace_once(
        source,
        "    // 0x8c08d136: add r0,r2\n    c.r[2] += c.r[0];\n",
        (
            "    // 0x8c08d136: add r0,r2\n"
            f"    if ({ns}combat_active()) c.r[2] = {ns}spin_half_step(m.read32(c.r[15] + 36u), c.r[2]);\n"
            "    c.r[2] += c.r[0];\n"
        ),
        "s3d_grenade_spin_angle",
    )
    for dec_pc, add_pc, lbl in [
        ("0x8c15e2ce", "0x8c15e2da", "fn_8c15e2a2"),
        ("0x8c17d32a", "0x8c17d336", "fn_8c17d2fe"),
    ]:
        source = _replace_once(
            source,
            f"    // {dec_pc}: sub r3,r0\n    c.r[0] -= c.r[3];\n",
            (
                f"    // {dec_pc}: sub r3,r0\n"
                f"    if (!{ns}combat_active() || {ns}phys_post_step_allow(m, m.read32(c.r[15] + 8u)))\n"
                "        c.r[0] -= c.r[3];\n"
            ),
            f"s3d_{lbl}_spin_decay",
        )
        source = _replace_once(
            source,
            f"    // {add_pc}: add r3,r0\n    c.r[0] += c.r[3];\n",
            (
                f"    // {add_pc}: add r3,r0\n"
                f"    if ({ns}combat_active()) c.r[0] = {ns}spin_half_step(m.read32(c.r[15] + 8u), c.r[0]);\n"
                "    c.r[0] += c.r[3];\n"
            ),
            f"s3d_{lbl}_spin_angle",
        )

    # S3E. Both the level and reinforcement interpreters use WAIT (opcode 6).
    # On a secondary substep use its normal yield, without starting or counting
    # another tick. Returning without yield would spin in the script interpreter.
    source = _insert_after(
        source,
        "    // 0x8c0b4130: bf 0x8c0b414c\n    c.cycles += 16;\n",
        f"    if ({ns}combat_active() && !{ns}periodic_helper_allow(0x8c0b411cu, m)) "
        "{ c.cycles += 1; goto L_8c0b416a; }\n",
        "script_wait_tick",
    )
    source = _motion_distances(source, ns)
    source = _object_sweeps(source, ns)
    source = _compound_sweeps(source, ns)
    source = _motion_waits(source, ns)

    # 3. Wrap fn_8c06d21c (ambient / generic pos integrator)
    source = _replace_once(
        source,
        "void fn_8c06d21c(Ctx& c, Memory& m) { fn_8c06d21c__resume(c, m, 0); }",
        (
            "void fn_8c06d21c(Ctx& c, Memory& m) {\n"
            f"    const auto p2_saved = {ns}combat_active() ? {ns}move_d21c_pre(c, m) : {ns}SavedD21c{{}};\n"
            "    fn_8c06d21c__resume(c, m, 0);\n"
            f"    if (p2_saved.active) {ns}move_d21c_post(c, m, p2_saved);\n"
            "}"
        ),
        "wrap_fn_8c06d21c",
    )

    # 4. Wrap fn_8c072510 (universal swept terrain/player/enemy/bullet/truck integrator)
    source = _replace_once(
        source,
        "void fn_8c072510(Ctx& c, Memory& m) { fn_8c072510__resume(c, m, 0); }",
        (
            "void fn_8c072510(Ctx& c, Memory& m) {\n"
            f"    const auto p2_saved = {ns}combat_active() ? {ns}move_72510_pre(c, m) : {ns}Saved72510{{}};\n"
            "    fn_8c072510__resume(c, m, 0);\n"
            f"    if (p2_saved.active) {ns}move_72510_post(c, m, p2_saved);\n"
            "}"
        ),
        "wrap_fn_8c072510",
    )

    # 5. Player jump gravity parity & air horizontal control in fn_8c07e992
    source = _replace_once(
        source,
        "    // 0x8c07e9d8: mov.l r1,@(12,r2)\n    m.write32(c.r[2] + 12u, c.r[1]);\n",
        (
            "    // 0x8c07e9d8: mov.l r1,@(12,r2)\n"
            f"    if (!{ns}combat_active() || !{ns}player_air_skip_gravity(c.r[2]))\n"
            "        m.write32(c.r[2] + 12u, c.r[1]);\n"
        ),
        "player_air_gravity",
    )
    source = _insert_before(
        source,
        "    // 0x8c07ea36: neg r0,r0\n",
        f"    if ({ns}combat_active()) c.r[0] += 1u;\n",
        "player_air_vx_shift",
    )

    # 6. Player air state timer (player_data+26) in fn_8c0842f4
    source = _replace_once(
        source,
        "    // 0x8c08432c: bt 0x8c084336\n    c.cycles += 6;\n    if (c.t) { c.cycles += 1; goto L_8c084336; }\n",
        (
            "    // 0x8c08432c: bt 0x8c084336\n"
            "    c.cycles += 6;\n"
            f"    if (c.t || {ns}skip_30hz_event()) {{ c.cycles += 1; goto L_8c084336; }}\n"
        ),
        "player_air_timer_26",
    )

    # 7. Camera X/Y scroll smoothing wrappers & auto-scroll half-step
    source = _replace_once(
        source,
        "void fn_8c06658c(Ctx& c, Memory& m) { fn_8c06658c__resume(c, m, 0); }",
        (
            "void fn_8c06658c(Ctx& c, Memory& m) {\n"
            f"    if ({ns}combat_active() && {ns}cam_x_pre(c, m)) return;\n"
            "    fn_8c06658c__resume(c, m, 0);\n"
            f"    if ({ns}combat_active()) {ns}cam_x_post(c, m);\n"
            "}"
        ),
        "wrap_fn_8c06658c",
    )
    source = _replace_once(
        source,
        "void fn_8c0666d4(Ctx& c, Memory& m) { fn_8c0666d4__resume(c, m, 0); }",
        (
            "void fn_8c0666d4(Ctx& c, Memory& m) {\n"
            f"    if ({ns}combat_active() && {ns}cam_y_pre(c, m)) return;\n"
            "    fn_8c0666d4__resume(c, m, 0);\n"
            f"    if ({ns}combat_active()) {ns}cam_y_post(c, m);\n"
            "}"
        ),
        "wrap_fn_8c0666d4",
    )
    source = _insert_after(
        source,
        "    // 0x8c0668d0: shll8 r3\n    c.r[3] <<= 8;\n",
        f"    if ({ns}combat_active()) c.r[3] = {ns}cam_autoscroll_half(c.r[3]);\n",
        "cam_autoscroll_half",
    )
    source = _fixed_background_scroll(source, ns)

    # 8. Central sprite animation bytecode VM (fn_8c078f30):
    #    - 0x8c07905c: native 60Hz timing by omitting the 2INT `shll r0` (*2)!
    #    - 0x8c078f58: gate task+40 countdown to phase == 0.
    source = _replace_once(
        source,
        "    // 0x8c07905c: shll r0\n    c.t = c.r[0] >> 31; c.r[0] <<= 1;\n",
        (
            "    // 0x8c07905c: shll r0\n"
            f"    if (!{ns}combat_active() || {ns}full_animation_step()) {{ c.t = c.r[0] >> 31; c.r[0] <<= 1; }}\n"
        ),
        "anim_vm_native_60hz_speed",
    )
    source = _replace_once(
        source,
        "    // 0x8c078f58: bf 0x8c078f64\n    c.cycles += 6;\n    if (!c.t) { c.cycles += 1; goto L_8c078f64; }\n",
        (
            "    // 0x8c078f58: bf 0x8c078f64\n"
            "    c.cycles += 6;\n"
            f"    if (!c.t || {ns}skip_30hz_event()) {{ c.cycles += 1; goto L_8c078f64; }}\n"
        ),
        "anim_vm_task40_timer",
    )

    # 9. Stage timer (fn_8c06bc18 @ 0x8c06bc60)
    source = _replace_once(
        source,
        "    if (c.t && !::dream::mslug6::cheats::freeze_time()) { c.cycles += 1; goto L_8c06bc68; }\n",
        f"    if (c.t && !::dream::mslug6::cheats::freeze_time() && !{ns}skip_30hz_event()) {{ c.cycles += 1; goto L_8c06bc68; }}\n",
        "stage_timer_gate",
    )

    # 10. Player Rush (+0x6E/+0x6C), invuln (+0x18), weapon cooldown (+0x3D) in fn_8c0859d8,
    #     plus player_data+68/+69 timers in fn_8c086034 and rapid-fire cancel cadence in
    #     fn_8c087b40 (single-shot, +2 vb), fn_8c08836c (HMG, +1 vb), fn_8c08803c (flame/laser, +1 vb).
    source = _replace_once(
        source,
        "    if (::dream::mslug6::cheats::hold_rush(m, m.read32(c.r[15] + 12u)) || !c.t) { c.cycles += 1; goto L_8c085a40; }\n",
        f"    if (::dream::mslug6::cheats::hold_rush(m, m.read32(c.r[15] + 12u)) || {ns}skip_30hz_event() || !c.t) {{ c.cycles += 1; goto L_8c085a40; }}\n",
        "player_rush_gate",
    )
    source = _replace_once(
        source,
        "    // 0x8c085b78: bt 0x8c085be2\n    c.cycles += 20;\n    if (c.t) { c.cycles += 1; goto L_8c085be2; }\n",
        (
            "    // 0x8c085b78: bt 0x8c085be2\n"
            "    c.cycles += 20;\n"
            f"    if (c.t || {ns}skip_30hz_event()) {{ c.cycles += 1; goto L_8c085be2; }}\n"
        ),
        "player_invuln_timer_24",
    )
    source = _replace_once(
        source,
        "    // 0x8c085eb4: bt 0x8c085efe\n    c.cycles += 6;\n    if (c.t) { c.cycles += 1; goto L_8c085efe; }\n",
        (
            "    // 0x8c085eb4: bt 0x8c085efe\n"
            "    c.cycles += 6;\n"
            f"    if (c.t || {ns}skip_30hz_event()) {{ c.cycles += 1; goto L_8c085efe; }}\n"
        ),
        "player_weapon_timer_61",
    )
    source = _replace_once(
        source,
        "    // 0x8c086106: bt 0x8c086112\n    c.cycles += 10;\n    if (c.t) { c.cycles += 1; goto L_8c086112; }\n",
        (
            "    // 0x8c086106: bt 0x8c086112\n"
            "    c.cycles += 10;\n"
            f"    if (c.t || {ns}skip_30hz_event()) {{ c.cycles += 1; goto L_8c086112; }}\n"
        ),
        "player_cd_68",
    )
    source = _replace_once(
        source,
        "    // 0x8c086122: add #-1,r3\n    c.r[3] += static_cast<std::uint32_t>((-1));\n",
        (
            "    // 0x8c086122: add #-1,r3\n"
            f"    if (!{ns}skip_30hz_event()) c.r[3] += static_cast<std::uint32_t>((-1));\n"
        ),
        "player_lock_69",
    )
    source = _replace_once(
        source,
        "    // 0x8c087b88: bt 0x8c087bc0\n    c.cycles += 7;\n    if (c.t) { c.cycles += 1; goto L_8c087bc0; }\n",
        (
            "    // 0x8c087b88: bt 0x8c087bc0\n"
            "    c.cycles += 7;\n"
            f"    if ({ns}combat_active() && {ns}player_fire_cancel_hold(c.r[3], !c.t, 2u)) c.t = true;\n"
            "    if (c.t) { c.cycles += 1; goto L_8c087bc0; }\n"
        ),
        "single_shot_fire_cancel_hold",
    )
    # All users of the common cancellable shot state share this assignment.
    # Suppress only a reservation that the terminal WAIT would supersede.
    source = _replace_once(
        source,
        "    // 0x8c087ba4: mov.l r3,@(16,r2)\n    m.write32(c.r[2] + 16u, c.r[3]);\n",
        "    // 0x8c087ba4: mov.l r3,@(16,r2)\n"
        f"    if (!{ns}final_cancel_window(m, c.r[2])) m.write32(c.r[2] + 16u, c.r[3]);\n",
        "upper_body_terminal_wait",
    )
    # Only the reserved upper-body action goes through this indirect call.
    # Leave the direct fire calls, input poll and lower-body update live.
    source = _replace_once(
        source,
        "        c.pc = 0x8c085a46u; call_indirect(c, m, target);\n",
        "        c.pc = 0x8c085a46u;\n"
        f"        if (target != 0x8c087ca8u || !{ns}hold_ordered_transition())\n"
        "            call_indirect(c, m, target);\n",
        "reserved_upper_body_action",
    )
    source = _replace_once(
        source,
        "    // 0x8c0883ca: bt 0x8c0883ee\n    c.cycles += 6;\n    if (c.t) { c.cycles += 1; goto L_8c0883ee; }\n",
        (
            "    // 0x8c0883ca: bt 0x8c0883ee\n"
            "    c.cycles += 6;\n"
            f"    if ({ns}combat_active() && {ns}player_fire_cancel_hold(c.r[2], !c.t, 1u)) c.t = true;\n"
            "    if (c.t) { c.cycles += 1; goto L_8c0883ee; }\n"
        ),
        "hmg_fire_cancel_hold",
    )
    source = _replace_once(
        source,
        "    // 0x8c08809a: bt 0x8c0880be\n    c.cycles += 6;\n    if (c.t) { c.cycles += 1; goto L_8c0880be; }\n",
        (
            "    // 0x8c08809a: bt 0x8c0880be\n"
            "    c.cycles += 6;\n"
            f"    if ({ns}combat_active() && {ns}player_fire_cancel_hold(c.r[2], !c.t, 1u)) c.t = true;\n"
            "    if (c.t) { c.cycles += 1; goto L_8c0880be; }\n"
        ),
        "flame_fire_cancel_hold",
    )

    # 11. Derived spawn velocity compensation in fn_8c061b90 (curr - prev -> *2)
    source = _replace_once(
        source,
        "void fn_8c061b90(Ctx& c, Memory& m) { fn_8c061b90__resume(c, m, 0); }",
        (
            "void fn_8c061b90(Ctx& c, Memory& m) {\n"
            "    const std::uint32_t p2_dst = c.r[5];\n"
            "    fn_8c061b90__resume(c, m, 0);\n"
            f"    if ({ns}combat_active()) {ns}spawn_vel_post(m, p2_dst);\n"
            "}"
        ),
        "wrap_fn_8c061b90",
    )

    return source
