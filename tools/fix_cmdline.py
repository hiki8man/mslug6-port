import io
import sys

path = sys.argv[1]
with io.open(path, "r", encoding="utf-8", errors="replace") as f:
    text = f.read()
bad = 'if not defined BUILD_DIR set "BUILD_DIR=build"\\`r\\`n'
good = 'if not defined BUILD_DIR set "BUILD_DIR=build"\n'
if bad in text:
    text = text.replace(bad, good)
    print("fixed backtick newline")
elif '`r`n' in text:
    text = text.replace('`r`n', '\n')
    print("fixed generic backtick newline")
with io.open(path, "w", encoding="utf-8", newline="\n") as f:
    f.write(text)
for line in text.split("\n"):
    if "BUILD_DIR" in line:
        print(repr(line))
