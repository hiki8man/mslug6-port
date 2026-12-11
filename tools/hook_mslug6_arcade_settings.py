#!/usr/bin/env python3
"""Add the credit settings, Rush gauge colours, and bottom HUD hooks."""

import argparse
from pathlib import Path

from hook_mslug6_maximum_brightness import hook_rush_gauge


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8")
    include = '#include "dream/runtime/sh4/abi.h"\n'
    declaration = (
        "namespace dream::boot {\n"
        "void apply_mslug6_credit_rules(::dream::Memory&);\n"
        "std::uint32_t mslug6_overscan_hud_row_offset() noexcept;\n"
        "}\n"
    )
    site = "    c.r[1] = 0x8c2ef834u;\n"
    if source.count(include) != 1 or source.count(site) != 1:
        raise ValueError("expected a single read of the starting lives at 0x8c07a96e")
    source = source.replace(include, include + declaration)
    source = source.replace(site, "    ::dream::boot::apply_mslug6_credit_rules(m);\n" + site)

    # The hostage counters and Rush multiplier use 16-pixel FIX rows.
    # The shared weapon and Rush fill anchors use two output pixels per unit.
    # The fill's y coordinate is measured up from the bottom of the screen.
    row = "::dream::boot::mslug6_overscan_hud_row_offset()"
    for instruction, assignment, value, offset in (
        ("8c07bc3e: mov #60,r1", "c.r[1] =", 60, f"+ {row}"),
        ("8c07bc50: mov.w 0x8c07bcc6,r2", "c.r[2] =", 1148, f"+ {row}"),
        ("8c07bd22: mov.w 0x8c07bd56,r1", "c.r[1] =", 208, f"+ 8u * {row}"),
        ("8c07bfa4: mov #16,r5", "c.r[5] =", 16, f"- 8u * {row}"),
        ("8c07bff4: add #28,r0", "c.r[0] +=", 28, f"+ {row}"),
    ):
        location = f"    // 0x{instruction}\n    {assignment} "
        original = location + f"static_cast<std::uint32_t>({value});\n"
        if source.count(original) != 1:
            raise ValueError(f"expected one bottom HUD anchor at 0x{instruction}")
        source = source.replace(original, location + f"{value}u {offset};\n")
    args.output.write_text(hook_rush_gauge(source), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
