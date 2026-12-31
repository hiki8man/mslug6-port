"""Opt-in post-pass for dream-translate's dispatcher-facing SH-4 entries.

Run after other specializations and before splitting/packing a translation
unit. Only clone explicitly selected symbols with known entry wrappers.
Calls to unselected code remain normal calls and may still throw.
"""

import argparse
from pathlib import Path
import re


_NAME = r"fn_[0-9a-f]{8}(?:_[0-9a-f]{8})?"
_ARGS = "(Ctx& c, Memory& m"
_RESUME = _ARGS + ", std::uint32_t resume_pc) {"
_START = re.compile(r"^static void (" + _NAME + r")__resume" + re.escape(_RESUME), re.M)
_CALL = re.compile(r"\b(" + _NAME + r")\(c, m\);")
_INDIRECT = re.compile(r"\bcall_indirect\(c, m, (target|0x[0-9a-f]{8}u)\);")
_REG = "register_functions(kTable, sizeof kTable / sizeof kTable[0]);"


def _convert(body, selected):
    # The emitter uses only plain returns. Do not rewrite lambdas, adapter
    # hooks, custom bodies or future control-flow formats speculatively.
    if any(word in body for word in ("[&", "[]", "::game::", "catch (")):
        return None
    if re.search(r"\breturn\b(?!;)", body):
        return None
    body = body.replace("if (rte(c, m)) return; nonlocal_return(c, m, c.pc);",
                        "return dispatch_rte(c, m);")
    body = body.replace("return;", "return false;")
    body = body.replace("nonlocal_return(c, m, rts_target);",
                        "{ c.pc = rts_target; return true; }")
    body = body.replace("deliver_irq(c, m);", "if (dispatch_poll(c, m)) { return true; }")
    body = _INDIRECT.sub(r"if (dispatch_call(c, m, \1)) { return true; }", body)
    body = _CALL.sub(lambda match: f"if (dispatch_call(c, m, &{match[1]})) {{ return true; }}"
                     if match[1] in selected else match[0], body)
    if re.search(r"\b(?:nonlocal_return|rte|deliver_irq|call_indirect)\s*\(", body):
        return None
    return body + "\n    return false;\n}\n"


def _clone(source, match, selected):
    name = match[1]
    end = source.index("\n}", match.end())
    resume = _convert(source[match.end():end], selected)
    if resume is None:
        return None
    wrapper = f"void {name}{_ARGS}) {{ "
    plain = f"{name}__resume(c, m, 0); }}"
    fp0 = f"static void {name}__fp0{_ARGS}) {{"
    offset = end + 3
    entry = f"static bool {name}__dispatch{_RESUME}"
    if source.startswith(wrapper + plain + "\n", offset):
        return entry + resume
    if not source.startswith(fp0, offset):
        return None
    start = offset + len(fp0)
    end = source.index("\n}", start)
    guard = "(c.fpscr & (FPSCR_PR | FPSCR_SZ)) == 0"
    if not source.startswith(wrapper + f"if ({guard}) {{ {name}__fp0(c, m); return; }} " +
                             plain + "\n", end + 3):
        return None
    fast = _convert(source[start:end], selected)
    if fast is None:
        return None
    return (f"static bool {name}__dispatch_fp0{_ARGS}) {{" + fast + entry +
            f"\n    if (!resume_pc && {guard}) return {name}__dispatch_fp0(c, m);" + resume)


def specialize(source, symbols):
    """Return the new source and the bound symbols. Unknown wrappers stay untouched."""
    selected = set(symbols)
    clones = {}
    for match in _START.finditer(source):
        if match[1] not in selected:
            continue
        clone = _clone(source, match, selected)
        if clone:
            clones[match[1]] = clone
    if not clones:
        return source, ()
    if source.count(_REG) != 1 or source.count("struct Registrar {\n") != 1:
        raise ValueError("expected one ordinary AOT table registrar")
    entries = "".join(f"    {{&{n}, &{n}__resume, &{n}__dispatch}},\n" for n in clones)
    code = ("\n".join(clones.values()) + "static const DispatchEntry kDispatch[] = {\n" +
            entries + "};\n")
    source = source.replace("struct Registrar {\n", code + "struct Registrar {\n")
    source = source.replace(_REG, _REG +
                            " register_dispatch_entries(kDispatch, sizeof kDispatch / sizeof kDispatch[0]);")
    return '#include "dream/runtime/sh4/dispatch_return.h"\n' + source, tuple(clones)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("symbols", nargs="+")
    args = parser.parse_args()
    if args.source.resolve() == args.output.resolve():
        parser.error("use a separate output file")
    text, bound = specialize(args.source.read_text(encoding="utf-8"), args.symbols)
    args.output.write_text(text, encoding="utf-8", newline="\n")
    print("dispatch entries:", *bound)
