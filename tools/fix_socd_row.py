import io
import sys

path = sys.argv[1]
s = io.open(path, encoding="utf-8").read()

old = "| SOCD cleaning | `runtime/boot/boot_main.cpp` (`Socd`, opposite-direction cleaning on the stick) | Left+right or up+down held together resolve to neutral before the pad is built |"

new = ("| SOCD cleaning | `runtime/boot/boot_main.cpp` (`Socd`, GSC2007 third-revision cleaning) | "
       "Opposite directions cancel the one already held, the pair never coexists, and the first "
       "frame of a switch reads neutral, so a fast roll cannot reverse in one frame |")

if old not in s:
    raise SystemExit("socd row not found")
s = s.replace(old, new, 1)
io.open(path, "w", encoding="utf-8", newline="\n").write(s)
print("socd row corrected")
