"""Check known Windows loader regressions in the launcher, framework and SDL.

Only inspect the normal PE import directory. Delay-loaded graphics drivers may
be absent at launch. This check does not certify OS or driver compatibility.
"""

import argparse
from pathlib import Path
from struct import unpack_from


def imports(image):
    pe = unpack_from("<I", image, 0x3C)[0]
    if image[pe : pe + 4] != b"PE\0\0":
        raise ValueError("expected a Windows PE file")
    machine, count, size = unpack_from("<HH12xH", image, pe + 4)
    opt = pe + 24
    subsystem = unpack_from("<HH", image, opt + 48)
    width = {0x10B: 4, 0x20B: 8}[unpack_from("<H", image, opt)[0]]
    sections = [unpack_from("<4I", image, opt + size + i * 40 + 8) for i in range(count)]

    def offset(rva):
        for _, base, raw_size, raw in sections:
            if base <= rva < base + raw_size:
                return raw + rva - base
        raise ValueError(f"unmapped PE address {rva:#x}")

    def name(rva):
        start = offset(rva)
        return image[start : image.index(b"\0", start)].decode("ascii")

    directory = opt + (96 if width == 4 else 112)
    desc = offset(unpack_from("<I", image, directory + 8)[0])
    symbols = set()
    while True:
        lookup, dll, first = unpack_from("<I8xII", image, desc)
        if not dll:
            return machine, subsystem, symbols
        symbols.add(name(dll).lower())
        entry = offset(lookup or first)
        while value := unpack_from("<I" if width == 4 else "<Q", image, entry)[0]:
            if not value & (1 << (8 * width - 1)):  # skip ordinal imports
                symbols.add(name(value + 2))
            entry += width
        desc += 20


def check(path, xp, *, x86=False, standalone=False):
    machine, subsystem, symbols = imports(path.read_bytes())
    target = (5, 1) if xp else (6, 1)
    if machine != (0x14C if xp or x86 else 0x8664) or subsystem > target:
        raise SystemExit(f"{path}: wrong architecture {machine:#x} or subsystem {subsystem}")
    blocked = {
        "CreateFile2", "CopyFile2", "GetSystemTimePreciseAsFileTime", "WaitOnAddress",
        "WakeByAddressAll", "WakeByAddressSingle", "GetDpiForWindow", "SetThreadDescription",
        "d3d11.dll", "d3d9.dll", "dxgi.dll", "d3dcompiler_47.dll", "vulkan-1.dll",
    }
    if xp:
        if "msvcrt.dll" in symbols:
            blocked.update({"_wfopen_s", "_wfreopen_s"})
        blocked.update({
            "inet_pton", "inet_ntop", "InetPtonW", "InetNtopW", "ConvertThreadToFiberEx",
            "InitializeCriticalSectionEx", "CreateEventExW", "GetTickCount64", "FlsAlloc",
            "FlsFree", "FlsGetValue", "FlsSetValue", "CreateWaitableTimerExW", "SetWaitableTimerEx",
            "GetFileInformationByHandleEx", "SetFileInformationByHandle", "GetLocaleInfoEx",
            "LCMapStringEx", "CompareStringEx", "GetFinalPathNameByHandleW",
        })
        blocked.update(s for s in symbols if "SRWLock" in s or "ConditionVariable" in s)
    blocked.update(s for s in symbols if s.startswith(("api-ms-win-", "msvcp14", "vcruntime14")))
    if standalone:
        # The release package does not ship compiler or compression runtimes.
        blocked.update({
            "libgcc_s_dw2-1.dll", "libgcc_s_sjlj-1.dll", "libgcc_s_seh-1.dll",
            "libstdc++-6.dll", "libwinpthread-1.dll", "libc++.dll", "libc++abi.dll",
            "libunwind.dll", "libzstd.dll", "libzstd-1.dll", "zstd.dll", "zlib1.dll",
        })
    if found := sorted(symbols & blocked):
        raise SystemExit(f"{path}: unsupported direct imports: {', '.join(found)}")
    print(f"{path.name}: machine={machine:#x}, subsystem={subsystem[0]}.{subsystem[1]:02d}, imports OK")


if __name__ == "__main__":
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--standalone", action="store_true",
                      help="reject direct dependencies on unpackaged compiler and compression DLLs")
    args.add_argument("target", choices=("win7", "win7-x86", "xp"))
    args.add_argument("files", nargs="+", type=Path)
    options = args.parse_args()
    for file in options.files:
        check(file, options.target == "xp", x86=options.target == "win7-x86",
              standalone=options.standalone)
