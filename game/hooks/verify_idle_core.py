"""Mark a replaceable core only when the final translation propagates the idle RTE."""

from pathlib import Path
import sys


def verified(parts):
    sites = ["c.pc = 0x8c037950u; if (rte(c, m)) return; nonlocal_return(c, m, c.pc);"]
    for pc, callee in ((0x8C01C64A, "nindows_yield"), (0x8C01C4DC, "nindows_yield_inner"),
                       (0x8C01C412, "nindows_switch_task")):
        sites.append(f"c.pc = 0x{pc:08x}u; {callee}(c, m);\n"
                     "        if (deferred_rte_pending(c)) return;\n"
                     f"    }}\nL_{pc + 4:08x}:")
    counts = [0] * len(sites)
    for part in parts:
        source = Path(part).read_text(encoding="utf-8")
        for i, site in enumerate(sites):
            counts[i] += source.count(site)
    return all(count == 1 for count in counts)


if __name__ == "__main__":
    marker = 'extern "C" __declspec(dllexport) void ms6_guarded_idle_v1() {}\n'
    Path(sys.argv[1]).write_text(marker if verified(sys.argv[2:]) else "", encoding="ascii")
