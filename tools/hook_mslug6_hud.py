#!/usr/bin/env python3
"""Align the credit counters and make room for the original difficulty label."""

import argparse
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8")

    include = '#include "dream/runtime/sh4/abi.h"\n'
    read = "    c.r[0] = static_cast<std::uint32_t>(static_cast<std::int32_t>("
    p1_site = "    // 0x8c05dad4: mov #61,r0\n    c.r[0] = static_cast<std::uint32_t>(61);\n"
    p2_site = "    // 0x8c05dad8: mov.w 0x8c05db24,r0\n"
    p2_load = p2_site + "    c.r[0] = static_cast<std::uint32_t>(797);\n"
    if source.count(include) != 1:
        raise ValueError("expected the SH-4 ABI include in the HUD unit")
    if source.count(p1_site) != 1 or source.count(p2_load) != 1:
        raise ValueError("expected the VS credit counter positions at 0x8c05dad4 and 0x8c05dad8")
    declaration = "namespace dream::boot { bool mslug6_move_single_credit_counter(::dream::Memory&); }\n"
    source = source.replace(include, include + declaration)
    # The 640-pixel HUD has 40 columns. Mirror the 11-tile counter box around its centre.
    p1_column, row = divmod(61, 32)
    p2_tile = (40 - p1_column - 11) * 32 + row
    source = source.replace(p2_load, p2_site + f"    c.r[0] = {p2_tile}u;\n")
    # The caller passes the VS P2 position in stack slot +12 and the single position in +10.
    # FREE PLAY's two leading spaces align its last glyph with the end of the counter.
    for label, address in (("single credit counter", "8c05a8f8"), ("free play", "8c05a88a")):
        site = f"    // 0x{address}: mov.w @(10,r15),r0\n"
        original = site + read + "static_cast<std::int16_t>(m.read16(c.r[15] + 10u))));\n"
        if source.count(original) != 1:
            raise ValueError(f"expected the {label} tile load at 0x{address}")
        source = source.replace(
            original,
            site + read + "static_cast<std::int16_t>(m.read16(c.r[15] + "
            "(::dream::boot::mslug6_move_single_credit_counter(m) ? 12u : 10u)))));\n",
        )
    args.output.write_text(source, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
