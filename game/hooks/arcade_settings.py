#!/usr/bin/env python3
"""Add the credit settings, Rush gauge colours, and bottom HUD hooks."""

from maximum_brightness import hook_rush_gauge


def apply(source):
    # Another routine reads this address too. Match the instruction, not the split unit.
    site = "    // 0x8c07a96e: mov.l 0x8c07a99c,r1\n    c.r[1] = 0x8c2ef834u;\n"
    if source.count(site) != 1:
        raise ValueError("expected a single read of the starting lives at 0x8c07a96e")
    source = source.replace(site, "    ::dream::mslug6::settings::apply_credit_rules(m);\n" + site)

    # The hostage counters and Rush multiplier use 16-pixel FIX rows.
    # The shared weapon and Rush fill anchors use two output pixels per unit.
    # The fill's y coordinate is measured up from the bottom of the screen.
    row = "::dream::mslug6::patches::overscan_hud_row_offset()"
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
    return hook_rush_gauge(source)
