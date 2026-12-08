import difflib
import os

UP = os.environ["DREAM_RECOMP_DIR"]
PT = os.environ["PORT_SOURCE_DIR"]
rel = "runtime/boot/boot_main.cpp"
a = open(os.path.join(UP, *rel.split("/")), encoding="utf-8", errors="replace").read().split("\n")
b = open(os.path.join(PT, *rel.split("/")), encoding="utf-8", errors="replace").read().split("\n")
print("upstream", len(a), "port", len(b))
sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
for tag, i1, i2, j1, j2 in sm.get_opcodes():
    if tag == "equal":
        continue
    # Show hunks that mention boot setup / spg / intc / bios, which is what matters for bring-up.
    ctx = "\n".join(a[max(0, i1 - 3):i1 + 3] + b[j1:j2])
    if not any(w in ctx for w in ("setup_boot", "spg", "Spg", "holly", "Intc", "maple", "Maple", "bios", "Bios")):
        continue
    print("---", tag, "up", i1 + 1, "port", j1 + 1)
    for l in a[i1:i2][:8]:
        print("   -", l[:120])
    for l in b[j1:j2][:8]:
        print("   +", l[:120])
