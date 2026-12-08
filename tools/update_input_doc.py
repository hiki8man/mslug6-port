import io
import sys

path = sys.argv[1]
s = io.open(path, encoding="utf-8").read()

old = """through the board window at `0x600280` (active low) rather than through Maple. Keys are fixed:
WASD for directions, J/K/L/U/I for the five buttons, Enter to start, 5 for the coin. There is no
binding screen and no in-game menu in this build."""

new = """through the board window at `0x600280` (active low) rather than through Maple. Keys are fixed:
WASD for directions, J/K/L/U/I for the five buttons, Q for the right trigger, Enter to start, 5 for
the coin. There is no binding screen and no in-game menu in this build, no bindings file is read,
none is written, and `--bindings` is accepted only to say it is ignored. A `bindings.txt` left over
from an older build therefore cannot change a key: the launcher always installs
`Bindings::defaults()`."""

if old not in s:
    raise SystemExit("input paragraph not found")
s = s.replace(old, new, 1)
io.open(path, "w", encoding="utf-8", newline="\n").write(s)
print("input section updated")
