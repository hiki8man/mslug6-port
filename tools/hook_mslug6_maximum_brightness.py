#!/usr/bin/env python3
"""Hook the opening fades and Rush gauge into maximum brightness."""

import argparse
from pathlib import Path


def hook_rush_gauge(source):
    include = '#include "dream/runtime/sh4/abi.h"\n'
    if source.count(include) != 1:
        raise ValueError("expected the SH-4 ABI include")
    declaration = (
        "namespace dream::boot { std::uint32_t mslug6_rush_gauge_colour(std::uint32_t) noexcept; }\n"
    )
    source = source.replace(include, include + declaration)
    # These stores write the two gradient endpoints in the normal fill branch.
    for pc, offset in (("8c07bf22", 12), ("8c07bf5a", 8)):
        site = f"    // 0x{pc}: mov.l r0,@({offset},r15)\n"
        write = f"    m.write32(c.r[15] + {offset}u, "
        original = site + write + "c.r[0]);\n"
        if source.count(original) != 1:
            raise ValueError(f"expected one Rush gauge colour store at 0x{pc}")
        source = source.replace(
            original, site + write + "::dream::boot::mslug6_rush_gauge_colour(c.r[0]));\n"
        )
    return source


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8")

    include = '#include "dream/runtime/sh4/abi.h"\n'
    if source.count(include) != 1:
        raise ValueError("expected the SH-4 ABI include")
    source = source.replace(
        include,
        include + "namespace dream::boot { std::uint32_t mslug6_opening_fade_colour() noexcept; }\n",
    )
    # Each logo and the opening animation load the colour before calling the PVR fog setter.
    for pc, literal in (
        ("8c1bdb0c", "8c1bdb5c"),
        ("8c1c4f80", "8c1c4fd0"),
        ("8c1b86cc", "8c1b871c"),
        ("8c1b8914", "8c1b8950"),
    ):
        site = f"    // 0x{pc}: mov.l 0x{literal},r4\n"
        original = site + "    c.r[4] = 0xffc0c0bfu;\n"
        if source.count(original) != 2:
            raise ValueError(f"expected the opening fade colour load at 0x{pc} in both FP paths")
        source = source.replace(
            original, site + "    c.r[4] = ::dream::boot::mslug6_opening_fade_colour();\n"
        )
    args.output.write_text(source, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
