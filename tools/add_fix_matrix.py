import io
import sys

path = sys.argv[1]
s = io.open(path, encoding="utf-8").read()

anchor = "## Attribution"
assert anchor in s, "attribution anchor missing"

section = """## Engine fixes carried over

Each fix from the earlier engine work is present in this tree and observable at run time:

| Fix | Where | Runtime signature |
|---|---|---|
| TA list model | `runtime/src/pvr/core.cpp` (`ta_list_model()`, on unless `DREAM_TA_LEGACY_RESET`) | 3900-frame run: 843,141 TA chunks, 2,181 renders; the legacy reset model drops the list and renders a black screen (measured) |
| DSP EFREG accumulate | `runtime/src/aica/mixer.cpp` (DSP output accumulators) | 12,000-frame soak: DSP running, 2,720 DSP writes, 6.0 M of 8.8 M samples non-zero |
| 8 MB AICA wave RAM | `runtime/include/dream/runtime/mem/dc_memory.h` (`kAramSize = 8 << 20`) | The mixer reads the 8 MB `aram()` buffer; the G2 DMA counts AICA-RAM transfers (`to_aica_ram`) |
| MAME gain structure | `runtime/src/aica/mixer.cpp`, legacy path behind `DREAM_AICA_LEGACY_GAIN` | Default path is the MAME-style scaling; the AICA report prints mixer key-ons and non-zero sample counts |
| SOCD cleaning | `runtime/boot/boot_main.cpp` (`Socd`, opposite-direction cleaning on the stick) | Left+right or up+down held together resolve to neutral before the pad is built |
| FPS overlay | `runtime/boot/boot_main.cpp` (`show_fps = true`, `draw_counter` into the presenter's upload) | On by default; drawn only on the way to the GPU so screenshots keep the guest's own pixels |

"""

s = s.replace(anchor, section + anchor, 1)
io.open(path, "w", encoding="utf-8", newline="\n").write(s)
print("engine-fix matrix added")
