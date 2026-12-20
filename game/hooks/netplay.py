"""Mark MS6 loading calls on fresh function entry in the LAN translation only."""

import apply as offline


def apply(source: str) -> str:
    source = offline.apply(source)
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
