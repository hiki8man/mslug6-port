#!/usr/bin/env python3
"""Add the credit settings and Rush gauge hooks to the player code."""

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
    declaration = "namespace dream::boot { void apply_mslug6_credit_rules(::dream::Memory&); }\n"
    site = "    c.r[1] = 0x8c2ef834u;\n"
    if source.count(include) != 1 or source.count(site) != 1:
        raise ValueError("expected a single read of the starting lives at 0x8c07a96e")
    source = source.replace(include, include + declaration)
    source = source.replace(site, "    ::dream::boot::apply_mslug6_credit_rules(m);\n" + site)
    args.output.write_text(hook_rush_gauge(source), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
