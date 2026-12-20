"""Install the MS6 room settings and loading hooks in the LAN translation only."""

import apply as offline


def apply(source: str) -> str:
    source = offline.apply(source)
    # The game has finished reading (or initializing) the 26-byte game record.
    # Apply room rules before the system record is copied, then check the values
    # decoded by the game after the final blood flag write.
    for site, hook in (
        ("        c.pc = 0x8c0d920eu; fn_8c1dbb90(c, m);\n", "apply_ms6_room_rules"),
        ("    // 0x8c0d9336: mov #0,r0\n", "check_ms6_room_rules"),
    ):
        if source.count(site) != 1:
            raise ValueError(f"expected one room settings site for {hook}")
        indent = site[:len(site) - len(site.lstrip())]
        source = source.replace(site, f"{indent}extern void {hook}(Memory&);\n"
                                      f"{indent}{hook}(m);\n" + site)
    for pc in ("8c1b6f26", "8c069d3c", "8c0c901c", "8c06a4b0", "8c0d6ffc"):
        start = (f"static void fn_{pc}__resume(Ctx& c, Memory& m, "
                 "std::uint32_t resume_pc) {\n")
        if source.count(start) != 1:
            raise ValueError(f"expected one load entry for {pc}")
        source = source.replace(start, start +
            "    if (!resume_pc) {\n"
            "        extern void observe_ms6_load(std::uint32_t, std::uint32_t);\n"
            f"        observe_ms6_load(0x{pc}u, c.pr);\n"
            "    }\n")
    return source
