import difflib
import os

UP = os.environ["DREAM_RECOMP_DIR"]
KF = os.environ["PORT_SOURCE_DIR"]
rel = "runtime/src/sched/scheduler.cpp"
pa = os.path.join(UP, *rel.split("/"))
pb = os.path.join(KF, *rel.split("/"))
a = open(pa, encoding="utf-8", errors="replace").read().split("\n")
b = open(pb, encoding="utf-8", errors="replace").read().split("\n")
print("=== upstream ===")
for i, l in enumerate(a):
    print("%3d %s" % (i + 1, l))
print("=== kofxi (diff only) ===")
sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
for tag, i1, i2, j1, j2 in sm.get_opcodes():
    if tag == "equal":
        continue
    print("---", tag, "up", i1 + 1, "kf", j1 + 1)
    for l in a[i1:i2]:
        print("   -", l)
    for l in b[j1:j2]:
        print("   +", l)
