"""Allow a ready screen task to use the normal busy and buffer checks after a missed VBlank."""


def apply(source: str) -> str:
    branch = (
        "    // 0x8c022782: bf 0x8c0227d0\n"
        "    c.cycles += 3;\n"
        "    if (!c.t) { c.cycles += 1; goto L_8c0227d0; }\n"
    )
    if source.count(branch) != 1:
        raise ValueError("expected one MS6 ready-task VBlank check at 0x8c022782")
    return source.replace(
        branch,
        branch.replace("if (!c.t)",
                       "if (!c.t && !::dream::mslug6::patches::start_late_render(c, m))"),
    )
