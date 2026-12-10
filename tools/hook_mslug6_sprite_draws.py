#!/usr/bin/env python3
"""Mark sorted world sprite submissions in the translated gameplay shard."""

import argparse
from pathlib import Path

from hook_mslug6_map_preload import replace


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("unit", type=Path)
    args = parser.parse_args()
    source = args.unit.read_text(encoding="utf-8")
    include = '#include "dream/runtime/sh4/abi.h"\n'
    source = replace(source, include, include + '#include "game/sprite_draws.h"\n', 1)
    entry = "void fn_8c0cfcd8(Ctx& c, Memory& m) { "
    source = replace(source, entry, entry +
                     "[[maybe_unused]] ::dream::mslug6::SpriteGroup sprite_group; ", 1)
    entry = "void fn_8c0d08f2(Ctx& c, Memory& m) { "
    source = replace(source, entry, entry +
                     "[[maybe_unused]] ::dream::mslug6::SpritePass sprite_pass(c.pr); ", 1)
    record = "    // 0x8c0d1422: mov #102,r0\n"
    source = replace(source, record,
                     "    ::dream::mslug6::mark_sprite(c.r[1]);\n" + record, 2)
    submit = "        c.pc = 0x8c0d1a20u; fn_8c012508(c, m);\n"
    source = replace(source, submit,
                     "        const auto sprite_record = c.r[4] - 8u;\n" + submit +
                     "        ::dream::mslug6::submit_sprite(m, sprite_record);\n", 2)
    args.unit.write_text(source, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
