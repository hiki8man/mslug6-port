import difflib
import os

UP = os.environ["DREAM_RECOMP_DIR"]
KF = os.environ["PORT_SOURCE_DIR"]

for rel in ("runtime/src/sh4/abi_bare.cpp", "runtime/src/holly/g2dma.cpp",
            "runtime/src/sched/scheduler.cpp"):
    pa = os.path.join(UP, *rel.split("/"))
    pb = os.path.join(KF, *rel.split("/"))
    a = open(pa, encoding="utf-8", errors="replace").read().split("\n")
    b = open(pb, encoding="utf-8", errors="replace").read().split("\n")
    print("=" * 20, rel, "upstream", len(a), "kofxi", len(b))
    sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
    shown = 0
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal":
            continue
        shown += 1
        if shown > 10:
            break
        print("---", tag, "up", i1 + 1, "kf", j1 + 1)
        for l in a[i1:i2][:5]:
            print("   -", l[:110])
        for l in b[j1:j2][:5]:
            print("   +", l[:110])
