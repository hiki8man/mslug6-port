#!/usr/bin/env python3
"""Align the arcade HUD and bypass the gameplay masks in 480p."""

import argparse
from pathlib import Path


def replace_position(source, instruction, original, replacement):
    site = f"    // {instruction}\n"
    old = site + f"    {original}\n"
    if source.count(old) != 1:
        raise ValueError(f"expected one HUD position at {instruction}")
    return source.replace(old, site + f"    {replacement}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8")

    include = '#include "dream/runtime/sh4/abi.h"\n'
    read = "    c.r[0] = static_cast<std::uint32_t>(static_cast<std::int32_t>("
    if source.count(include) != 1:
        raise ValueError("expected the SH-4 ABI include in the HUD unit")
    declaration = (
        "namespace dream::boot {\n"
        "bool mslug6_move_single_credit_counter(::dream::Memory&);\n"
        "bool mslug6_skip_gameplay_overscan(::dream::Memory&);\n"
        "std::uint32_t mslug6_overscan_hud_row_offset() noexcept;\n"
        "}\n"
    )
    source = source.replace(include, include + declaration)

    # Both gameplay draw paths call the same routine to submit the two black bars.
    for address in ("8c05b404", "8c05b55c"):
        call = f"        c.pc = 0x{address}u; fn_8c0d3274(c, m);\n"
        if source.count(call) != 1:
            raise ValueError(f"expected one gameplay mask call at 0x{address}")
        source = source.replace(
            call,
            "        if (!::dream::boot::mslug6_skip_gameplay_overscan(m)) {\n"
            f"    {call}"
            "        }\n",
        )

    # The 640-pixel HUD has 40 columns. Mirror the 11-tile counter box around its centre.
    p1_column, row = divmod(61, 32)
    p2_tile = (40 - p1_column - 11) * 32 + row
    offset = "::dream::boot::mslug6_overscan_hud_row_offset()"
    for instruction, old, base in (
        ("0x8c05dad4: mov #61,r0", 61, 61),
        ("0x8c05dad8: mov.w 0x8c05db24,r0", 797, p2_tile),
        ("0x8c05dadc: mov.w 0x8c05db26,r0", 477, 477),
        ("0x8c05d11c: mov.w 0x8c05d156,r0", 573, 573),
    ):
        source = replace_position(
            source, instruction, f"c.r[0] = static_cast<std::uint32_t>({old});",
            f"c.r[0] = {base}u + {offset};",
        )

    # This title loop draws the two join prompts. Use the same VS flag as the
    # separate P1 and P2 credit counters before moving either prompt.
    source = replace_position(
        source, "0x8c05cf34: add #2,r0", "c.r[0] += static_cast<std::uint32_t>(2);",
        f"c.r[0] += 2u - (m.read8(0x8c386942u) != 0 ? {offset} : 0u);",
    )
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
