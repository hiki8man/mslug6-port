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
        source, entry, entry + "::dream::mslug6::patches::preload_map_resources(c, m); ", 1
    )
    # Only the in-stage animation switch. Stage setup at 0x8c0cc496 must run
    # the original open, including its file close and loading synchronization.
    pc = "        c.pc = 0x8c0cc784u;"
    source = replace(
        source,
        f"{pc} fn_8c0d7128(c, m);\n",
        f"{pc}\n"
        "        if (!::dream::mslug6::patches::reuse_map_resources(c, m)) fn_8c0d7128(c, m);\n",
        2,  # Also emitted in the caller's PR=0, SZ=0 fast path.
    )
    pc = "        c.pc = 0x8c0d717eu;"
    source = replace(
        source,
        f"{pc} ADXF_LoadPartitionNw(c, m);\n",
        f"{pc}\n"
        "        ::dream::mslug6::patches::before_partition_open(c, m);\n"
        "        ADXF_LoadPartitionNw(c, m);\n",
        1,
    )
    # The wrapper reaches this label only after ADXF_GetPtStat returns complete.
    label = "L_8c0d71c4:\n"
    source = replace(
        source, label, label + "    ::dream::mslug6::patches::remember_map_partition(c, m);\n", 1
    )
    return mark_countdown(source)
