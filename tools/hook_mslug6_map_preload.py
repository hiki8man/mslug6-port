#!/usr/bin/env python3
"""Hook the Metal Slug 6 map archive preload into the translated game."""

import argparse
from pathlib import Path

from hook_mslug6_warning_idle import mark_countdown


def replace(source, old, new, count):
    if source.count(old) != count:
        raise ValueError(f"expected {count} occurrences of {old.strip()}")
    return source.replace(old, new)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8")
    include = '#include "dream/runtime/sh4/abi.h"\n'
    declaration = """namespace dream::boot {
void preload_section_112(::dream::sh4::Ctx&, ::dream::Memory&);
bool reuse_section_112(::dream::sh4::Ctx&, ::dream::Memory&);
void cancel_section_112_preload(::dream::sh4::Ctx&, ::dream::Memory&);
}
"""
    source = replace(source, include, include + declaration, 1)
    entry = "void fn_8c0d6062(Ctx& c, Memory& m) { "
    source = replace(
        source, entry, entry + "::dream::boot::preload_section_112(c, m); ", 1
    )
    for site in ("8c0cc496", "8c0cc784"):
        pc = f"        c.pc = 0x{site}u;"
        source = replace(
            source,
            f"{pc} fn_8c0d7128(c, m);\n",
            f"{pc}\n"
            "        if (!::dream::boot::reuse_section_112(c, m)) fn_8c0d7128(c, m);\n",
            2,  # Also emitted in each caller's PR=0, SZ=0 fast path.
        )
    pc = "        c.pc = 0x8c0d717eu;"
    source = replace(
        source,
        f"{pc} ADXF_LoadPartitionNw(c, m);\n",
        f"{pc}\n"
        "        ::dream::boot::cancel_section_112_preload(c, m);\n"
        "        ADXF_LoadPartitionNw(c, m);\n",
        1,
    )
    args.output.write_text(mark_countdown(source), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
