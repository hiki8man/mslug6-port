#!/usr/bin/env python3
"""Mark sorted world sprite submissions in the translated gameplay shard."""

from map_preload import replace


def apply(source):
    include = '#include "dream/runtime/sh4/abi.h"\n'
    source = replace(source, include, include + '#include "game/render/sprite_draws.h"\n', 1)
    entry = "void fn_8c0cfcd8(Ctx& c, Memory& m) { "
    source = replace(source, entry, entry +
                     "[[maybe_unused]] ::dream::mslug6::SpriteGroup sprite_group; ", 1)
    # Exclude exactly the branches skipped by DIP 3's background, FIX and shadow
    # switches. Scope the marker to each call so nested sprite writers inherit it.
    # The shadow calls occur in both the normal and resumed translations.
    for pc, target, count in (
        ("8c05b52c", "8c0cc168", 1),  # background
        ("8c05b532", "8c0cda32", 1),
        ("8c05b5aa", "8c0d6062", 1),  # FIX tilemap
        ("8c07ae2e", "8c07bcdc", 1),  # FIX sprites (including the reserve weapon)
        ("8c07ae36", "8c07be1c", 1),
        ("8c0d0804", "8c0d08f2", 2),  # shadow projections
        ("8c0d0890", "8c0d08f2", 2),
    ):
        call = f"        c.pc = 0x{pc}u; fn_{target}(c, m);\n"
        source = replace(source, call,
                         "        [[maybe_unused]] ::dream::mslug6::UnfilteredLayer layer;\n"
                         + call, count)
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
