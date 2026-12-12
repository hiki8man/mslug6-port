#!/usr/bin/env python3
"""Hook the Metal Slug 6 map archive preload into the translated game."""

from warning_idle import mark_countdown


def replace(source, old, new, count):
    if source.count(old) != count:
        raise ValueError(f"expected {count} occurrences of {old.strip()}")
    return source.replace(old, new)


def apply(source):
    entry = "void fn_8c0d6062(Ctx& c, Memory& m) { "
    source = replace(
        source, entry, entry + "::dream::mslug6::patches::preload_section_112(c, m); ", 1
    )
    for site in ("8c0cc496", "8c0cc784"):
        pc = f"        c.pc = 0x{site}u;"
        source = replace(
            source,
            f"{pc} fn_8c0d7128(c, m);\n",
            f"{pc}\n"
            "        if (!::dream::mslug6::patches::reuse_section_112(c, m)) fn_8c0d7128(c, m);\n",
            2,  # Also emitted in each caller's PR=0, SZ=0 fast path.
        )
    pc = "        c.pc = 0x8c0d717eu;"
    source = replace(
        source,
        f"{pc} ADXF_LoadPartitionNw(c, m);\n",
        f"{pc}\n"
        "        ::dream::mslug6::patches::cancel_section_112_preload(c, m);\n"
        "        ADXF_LoadPartitionNw(c, m);\n",
        1,
    )
    return mark_countdown(source)
