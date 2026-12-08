#!/usr/bin/env python3
"""Add native hooks or deferred-return guards at selected generated call sites."""

import argparse
from pathlib import Path
import re


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("calls", nargs="+", metavar="SITE:TARGET")
    parser.add_argument("--before-hook", metavar="NAMESPACE::FUNCTION")
    args = parser.parse_args()

    source = args.source.read_text(encoding="utf-8")
    abi_include = '#include "dream/runtime/sh4/abi.h"\n'
    if source.count(abi_include) != 1:
        parser.error(f"{args.source}: expected one SH-4 ABI include")
    if args.before_hook:
        if not re.fullmatch(r"(?:[a-zA-Z_]\w*::)+[a-zA-Z_]\w*", args.before_hook):
            parser.error("expected a qualified C++ function name for --before-hook")
        namespace, hook = args.before_hook.rsplit("::", 1)
        declaration = f"namespace {namespace} {{ void {hook}(::dream::sh4::Ctx&, ::dream::Memory&); }}\n"
    else:
        declaration = '#include "dream/runtime/sh4/deferred_rte.h"\n'
    source = source.replace(abi_include, abi_include + declaration)
    for call in args.calls:
        if not re.fullmatch(r"[0-9a-f]{8}:[0-9a-f]{8}", call):
            parser.error(f"expected a call address pair SITE:TARGET, got {call}")
        site, target = call.split(":")
        set_pc = f"        c.pc = 0x{site}u;"
        invoke = f"fn_{target}(c, m);"
        statement = f"{set_pc} {invoke}\n"
        if source.count(statement) != 1:
            parser.error(f"{args.source}: expected one call from {site} to {target}")
        if args.before_hook:
            hooked_call = f"{set_pc}\n        {args.before_hook}(c, m);\n        {invoke}\n"
        else:
            hooked_call = statement + "        if (deferred_rte_pending(c)) return;\n"
        source = source.replace(statement, hooked_call)

    args.output.write_text(source, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
