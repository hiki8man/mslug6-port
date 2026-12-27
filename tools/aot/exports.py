"""Export the game's runtime and adapter entry points for replaceable MinGW cores.

Derive this list from the host, never from a particular set of translated
functions. Adding an SH-4 target does not add a dependency to framework.dll.
"""
import argparse
from pathlib import Path
import subprocess


def definitions(nm, paths, x86):
    output = subprocess.check_output(
        [nm, "-g", "--defined-only", "--format=posix", *paths])
    for line in output.decode("utf-8", "replace").splitlines():
        fields = line.split()
        if len(fields) < 2 or fields[1] not in ("T", "B", "D"):
            continue
        symbol = fields[0]
        # .def files use undecorated C names on i686. Keep C++ mangling.
        if x86 and symbol.startswith("_"):
            symbol = symbol[1:]
        yield symbol, fields[1]


def exports(runtime, adapter):
    names = set()
    for symbol, kind in runtime:
        if symbol == "_ZN5dream3sh410g_fn_cacheE":
            names.add(symbol + " DATA")
        elif kind == "T" and symbol.startswith(("_ZN5dream3sh4", "_ZN5dream4fenv")):
            names.add(symbol)
    for symbol, kind in adapter:
        if kind == "T" and symbol.startswith("_Z") and not symbol.startswith("_ZSt"):
            names.add(symbol)
    return "EXPORTS\n" + "".join(f"  {name}\n" for name in sorted(names))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nm", required=True)
    parser.add_argument("--x86", action="store_true")
    parser.add_argument("--unwind", action="append", default=[])
    parser.add_argument("--runtime", required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("adapter", nargs="+")
    args = parser.parse_args()
    data = exports(definitions(args.nm, [args.runtime], args.x86),
                   definitions(args.nm, args.adapter, args.x86)).encode("ascii")
    for service in args.unwind:
        data += f"  {service}\n".encode("ascii")
    if not args.out.exists() or args.out.read_bytes() != data:
        args.out.write_bytes(data)


if __name__ == "__main__":
    main()
