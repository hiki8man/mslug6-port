import io
import sys

path = sys.argv[1]
with io.open(path, "r", encoding="utf-8", errors="replace") as f:
    text = f.read()

old = '"%CMAKE_EXE%" --build build --target %TARGET% --parallel 20'
new = ('if not defined BUILD_DIR set "BUILD_DIR=build"\n'
       '"%CMAKE_EXE%" --build "%BUILD_DIR%" --target %TARGET% --parallel 20')
if old not in text:
    print("pattern not found")
else:
    text = text.replace(old, new)
    with io.open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("patched")
for line in text.split("\n"):
    if "BUILD_DIR" in line or "--build" in line:
        print(repr(line))
