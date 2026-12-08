import io
import sys

path = sys.argv[1]
s = io.open(path, encoding="utf-8").read()

start = s.find("Known rendering difference:")
if start < 0:
    raise SystemExit("known-difference section not found")
end = s.find("## Attribution", start)
if end < 0:
    raise SystemExit("attribution anchor not found")

replacement = """## Rebuild after touching a header

`configure-msvc.cmd` sets `CMAKE_DEPENDS_USE_COMPILER=OFF`, so a header change is not noticed by
ninja: the object files that include it stay as they were. The symptom is a binary that renders or
behaves like an older revision of the tree, which is exactly how the MODE SELECT backdrop looked
missing for several rounds. After editing a header, either touch the `.cpp` files that include it
or delete the build directory and configure again. The release binaries in `build/` and `build-win/`
were produced from a clean tree, and with a clean tree the MODE SELECT frame matches the reference
pixel for pixel.

"""

s = s[:start] + replacement + s[end:]
io.open(path, "w", encoding="utf-8", newline="\n").write(s)
print("stale-build note written, obsolete known-issue removed")
