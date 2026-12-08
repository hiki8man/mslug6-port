import io
import sys

path = sys.argv[1]
s = io.open(path, encoding="utf-8").read()

old = "| Video memory at frame 3388 | 8 MB, byte-identical | — |"
new = ("| Video memory at frame 3388 | 8 MB, byte-identical | — |\n"
       "| MODE SELECT frame 3387 | pixel-identical (sha 03fcc5036ccc486f) | same |")

if old not in s:
    raise SystemExit("table row anchor not found")
s = s.replace(old, new, 1)
io.open(path, "w", encoding="utf-8", newline="\n").write(s)
print("pixel-identical row added")
