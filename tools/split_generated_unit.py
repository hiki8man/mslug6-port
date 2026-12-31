#!/usr/bin/env python3
"""Split one dream-translate unit into several compile-sized units.

`dream-translate game` emits a single translation unit for the whole program. For a 3.4 MB SH-4
image that file is around 90 MB of C++, and one translation unit that size compiles slowly and
cannot use the machine's cores at all. This splits it into N units at function boundaries.

The generated file is machine written and regular. Each guest function is emitted as a *pair*:

    static void fn_<addr>__resume(Ctx& c, Memory& m, std::uint32_t resume_pc) { ...blocks... }
    void fn_<addr>(Ctx& c, Memory& m) { fn_<addr>__resume(c, m, 0); }

so a unit is cut at the `__resume` definition, never between the pair. Everything before the first
pair is the include block plus the forward declarations, which every part repeats. The registration
table follows the last pair inside its own anonymous namespace:

    namespace {
    constexpr FunctionEntry kTable[] = { ... };
    struct Registrar { ... } registrar;
    }  // namespace
    }  // namespace dream::gen

Each part gets the preamble, a slice of the pairs and a table with only its own functions, so every
function is defined and registered exactly once.

usage: split_generated_unit.py UNIT.cpp OUT_PREFIX PARTS
  writes OUT_PREFIX_NN.cpp for NN = 00 .. PARTS-1.
"""

import re
import sys

if __package__:
    from .fmac import specialize
else:
    from fmac import specialize

# Definition of the resume body: this is where a function's text starts.
RESUME_DEF = re.compile(r"^static void ([A-Za-z_]\w*)__resume\(Ctx& c, Memory& m, "
                        r"std::uint32_t resume_pc\) \{")
# The public wrapper follows it; it is part of the same unit.
PUBLIC_DEF = re.compile(r"^void ([A-Za-z_]\w*)\(Ctx& c, Memory& m\) \{")
TABLE_ROW = re.compile(r"\{\s*0x[0-9a-f]+u,\s*&([A-Za-z_]\w*),")


def split(unit_path, out_prefix, parts, transform=None, postprocess=None):
    with open(unit_path, "r", encoding="utf-8") as stream:
        source = stream.read()
    if transform:
        source = transform(source)
    lines = source.split("\n")
    del source

    defs_start = None
    table_start = None
    for i, line in enumerate(lines):
        if defs_start is None and RESUME_DEF.match(line):
            defs_start = i
        if "FunctionEntry kTable[]" in line:
            table_start = i
            break
    if defs_start is None or table_start is None:
        raise SystemExit(f"{unit_path}: cannot find the function definitions or the "
                         f"registration table")

    table_end = None
    for i in range(table_start, len(lines)):
        if lines[i].strip() == "};":
            table_end = i
            break
    if table_end is None:
        raise SystemExit(f"{unit_path}: the registration table has no closing brace")
    trailer = lines[table_end + 1:]

    # The table sits in an anonymous namespace whose opening line precedes it; every part repeats
    # that line, or each part would end with one closing brace too many.
    table_open = table_start
    inner_ns = ""
    if table_start > defs_start and lines[table_start - 1].strip() == "namespace {":
        inner_ns = lines[table_start - 1]
        table_open = table_start - 1

    preamble = lines[:defs_start]
    body = lines[defs_start:table_open]
    table_lines = lines[table_start:table_end + 1]

    blocks = []
    current = None
    for line in body:
        if RESUME_DEF.match(line):
            if current is not None:
                blocks.append(current)
            current = [line]
        elif current is not None:
            current.append(line)
    if current is not None:
        blocks.append(current)

    rows = {}
    for line in table_lines:
        m = TABLE_ROW.search(line)
        if m:
            rows[m.group(1)] = line
    if not rows:
        raise SystemExit(f"{unit_path}: the registration table has no rows")

    per = (len(blocks) + parts - 1) // parts
    total = 0
    for part in range(parts):
        chunk = blocks[part * per:(part + 1) * per]
        names = [RESUME_DEF.match(b[0]).group(1) for b in chunk]
        out = list(preamble)
        for block in chunk:
            out.extend(block)
        if inner_ns:
            out.append(inner_ns)
        out.extend(table_lines[:1])  # `constexpr FunctionEntry kTable[] = {`
        for name in names:
            if name in rows:
                out.append(rows[name])
        out.extend(table_lines[-1:])  # `};`
        out.extend(trailer)
        path = f"{out_prefix}_{part:02d}.cpp"
        content = specialize("\n".join(out))
        if postprocess:
            content = postprocess(content)
        unchanged = False
        try:
            with open(path, "r", encoding="utf-8", newline="") as f:
                unchanged = (f.read() == content)
        except FileNotFoundError:
            pass
        if not unchanged:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(content)
        total += len(names)
        suffix = " (unchanged)" if unchanged else ""
        print(f"  {path}: {len(chunk)} functions{suffix}")
    print(f"{out_prefix}: {total} functions in {parts} units")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        print(__doc__)
        raise SystemExit(2)
    split(sys.argv[1], sys.argv[2], int(sys.argv[3]))
