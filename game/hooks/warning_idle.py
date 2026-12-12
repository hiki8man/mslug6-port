#!/usr/bin/env python3
"""Guard the Metal Slug 6 idle thread's returns and mark the boot warning countdown."""


def replace(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"expected one occurrence of {old.strip()}")
    return source.replace(old, new)


def guard_idle_calls(source):
    include = '#include "dream/runtime/sh4/abi.h"\n'
    source = replace(source, include, include + '#include "dream/runtime/sh4/deferred_rte.h"\n')
    for pc, function in (
        ("8c01c64a", "nindows_yield"),
        ("8c01c4dc", "nindows_yield_inner"),
        ("8c01c412", "nindows_switch_task"),
    ):
        call = f"        c.pc = 0x{pc}u; {function}(c, m);\n"
        source = replace(source, call, call + "        if (deferred_rte_pending(c)) return;\n")
    return source


def mark_countdown(source):
    start = "    // 0x8c0cf32c: bra 0x8c0cf386\n"
    source = replace(source, start, "    ::dream::mslug6::patches::set_warning_countdown(true);\n" + start)
    for pc in ("8c0cf370", "8c0cf390"):
        label = f"L_{pc}:\n"
        source = replace(source, label, label + "    ::dream::mslug6::patches::set_warning_countdown(false);\n")
    return source
