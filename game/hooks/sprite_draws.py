#!/usr/bin/env python3
"""Mark sorted world sprite submissions in the translated gameplay shard."""

from map_preload import replace


def apply(source):
    include = '#include "dream/runtime/sh4/abi.h"\n'
    source = replace(source, include, include + '#include "game/render/sprite_draws.h"\n', 1)
    entry = "void fn_8c0cfcd8(Ctx& c, Memory& m) { "
    source = replace(source, entry, entry +
                     "[[maybe_unused]] ::dream::mslug6::SpriteGroup sprite_group; ", 1)
    entry = "void fn_8c0d08f2(Ctx& c, Memory& m) { "
    source = replace(source, entry, entry +
                     "[[maybe_unused]] ::dream::mslug6::SpritePass sprite_pass(c.pr); ", 1)
    record = "    // 0x8c0d1422: mov #102,r0\n"
    source = replace(source, record,
                     "    ::dream::mslug6::mark_sprite(c.r[1]);\n" + record, 2)
    # Reload the record from the guest stack at the common return point. A guest
    # interrupt inside the store-queue writer can unwind the host call and resume
    # directly at 0x8c0d1a24, bypassing any hook attached after fn_8c012508.
    submit = ("    // 0x8c0d1a24: mov.l @(4,r15),r2\n"
              "    c.r[2] = m.read32(c.r[15] + 4u);\n")
    source = replace(source, submit,
                     submit + "    ::dream::mslug6::submit_sprite(m, c.r[2]);\n", 2)
    return source
