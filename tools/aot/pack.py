"""Split only dream-translate's MinGW SH-4 partitions before the host link.

The final linker owns the function addresses, host references, compiler TLS,
exception tables, registration tables and the layout of each SH-4 code area.
Each compressed member is bound to one area in this one build. No PE input.
"""
import argparse
import ctypes
import hashlib
from pathlib import Path
import re
import struct
import tempfile

HEADER = struct.Struct("<HHIIIHH")
SECTION = struct.Struct("<8sIIIIIIHHI")
SYMBOL = struct.Struct("<8sIhHBB")
RELOC = struct.Struct("<IIH")
WORD = struct.Struct("<I")
IMAGE_SCN_LNK_NRELOC_OVFL = 0x01000000


def require(condition, message):
    if not condition:
        raise ValueError(message)


class ZstdEncoder:
    """Build-host libzstd. The native program uses libchdr's static decoder."""

    def __init__(self, library):
        require(library is not None, "Zstd requires --zstd-library FILE")
        path = Path(library).resolve(strict=True)
        # Python 3.8+ resolves dependent DLLs relative to this absolute path.
        try:
            self.lib = ctypes.CDLL(str(path))
        except OSError as error:
            width = struct.calcsize("P") * 8
            raise ValueError(f"cannot load {path} with {width}-bit Python: {error}") from error

        size, ptr, integer = ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int

        def bind(name, result, *args):
            fn = getattr(self.lib, "ZSTD_" + name)
            fn.argtypes = args
            fn.restype = result
            return fn

        self.create = bind("createCCtx", ptr)
        self.free = bind("freeCCtx", size, ptr)
        self.set_parameter = bind("CCtx_setParameter", size, ptr, integer, integer)
        self.bound = bind("compressBound", size, size)
        self.compress = bind("compress2", size, ptr, ptr, size, ptr, size)
        self.is_error = bind("isError", ctypes.c_uint, size)
        self.error_name = bind("getErrorName", ctypes.c_char_p, size)

    def checked(self, result):
        if self.is_error(result):
            raise ValueError("Zstd: " + self.error_name(result).decode("ascii", "replace"))
        return result

    def __call__(self, raw):
        # One independent frame per unit, with content length and native checksum.
        ctx = self.create()
        require(ctx, "cannot allocate Zstd context")
        try:
            self.checked(self.set_parameter(ctx, 100, 9))  # ZSTD_c_compressionLevel
            self.checked(self.set_parameter(ctx, 201, 1))  # ZSTD_c_checksumFlag
            capacity = self.checked(self.bound(len(raw)))
            dst = ctypes.create_string_buffer(capacity)
            length = self.checked(self.compress(ctx, dst, capacity, raw, len(raw)))
            return dst[:length]
        finally:
            self.free(ctx)


def relocation_range(obj, section, limit):
    """Return byte offsets of real COFF relocations, excluding the overflow record."""
    start, count = section[5], section[7]
    limit = min(limit, len(obj))
    if section[9] & IMAGE_SCN_LNK_NRELOC_OVFL:
        require(count == 0xFFFF and start and start + RELOC.size <= limit,
                "invalid COFF relocation overflow header")
        # The count includes this first dummy relocation.
        total, symbol, kind = RELOC.unpack_from(obj, start)
        require(total > 0xFFFF and symbol == 0 and kind == 0,
                "invalid COFF relocation overflow marker")
        start += RELOC.size
        count = total - 1
    end = start + count * RELOC.size
    require((not count or start) and end <= limit, "invalid COFF relocation range")
    return range(start, end, RELOC.size)


def split_unit(path, slot, bits):
    obj = bytearray(path.read_bytes())
    machine, count, _, symoff, nsyms, opt, _ = HEADER.unpack_from(obj)
    x86 = bits == 32
    ptr, addr, rel = (4, 6, 20) if x86 else (8, 1, 4)
    require(machine == (0x14C if x86 else 0x8664) and opt == 0, "unexpected COFF target")
    sections = [list(SECTION.unpack_from(obj, HEADER.size + i * SECTION.size)) for i in range(count)]
    names = [s[0].rstrip(b"\0") for s in sections]
    require(names.count(b".text") == names.count(b".ctors") == 1, "expected one SH-4 registrar")
    text_id, ctor_id = names.index(b".text") + 1, names.index(b".ctors") + 1
    text, ctor = sections[text_id - 1], sections[ctor_id - 1]
    require(ctor[3] == ptr and ctor[7] == 1 and text[3] and
            not (ctor[9] & IMAGE_SCN_LNK_NRELOC_OVFL),
            "unsupported section size or constructor count")
    next_table = min((s[5] for s in sections if s[5] > text[5]), default=symoff)
    text_relocs = relocation_range(obj, text, min(next_table, symoff))
    strings = symoff + SYMBOL.size * nsyms
    require(strings + WORD.unpack_from(obj, strings)[0] == len(obj), "bad COFF string table")
    require(b"register_functions" in obj[strings:] and b"__resume" in obj[strings:],
            "not a translated SH-4 unit")
    code = obj[text[4]:text[4] + text[3]]
    off, init, kind = RELOC.unpack_from(obj, ctor[5])
    require(off == 0 and kind == addr, "unexpected registrar relocation")

    def symbol(i):
        require(i < nsyms, "bad symbol index")
        return SYMBOL.unpack_from(obj, symoff + SYMBOL.size * i)

    require(symbol(init)[2] == text_id, "registrar is not in the translated unit")
    # Keep the compiler's registrar and its addend, but run it explicitly
    # only after every translated unit has been verified and installed.
    bindings = {}
    sites = bytearray()
    last = 0
    for offset in text_relocs:
        pos, target, kind = RELOC.unpack_from(obj, offset)
        require(pos + 4 <= len(code) and (kind == rel or (x86 and kind == addr)),
                f"unsupported SH-4 reference {kind} at {pos}")
        _, value, sec, *_ = symbol(target)
        if kind == rel and sec == text_id:
            # A branch within a partition has a known distance before linking.
            WORD.pack_into(code, pos, (WORD.unpack_from(code, pos)[0] + value - pos - 4) & 0xFFFFFFFF)
            continue
        index = bindings.setdefault(target, len(bindings))
        sites += struct.pack("<II", (pos - last) & 0xFFFFFFFF, index * 2 + (kind == addr))
        last = pos

    require(len(bindings) < 65533, "too many host bindings")
    # Give the system linker a page-aligned zero-fill area for this unit.
    # The other sections still refer to exactly the compiler's own symbols.
    capacity = (len(code) + 4095) & ~4095
    obj[text[4]:text[4]+text[3]] = bytes(text[3])
    text[0], text[3], text[4], text[5], text[7], text[9] = b".awsh4", capacity, 0, 0, 0, 0xC0D00080
    size = ptr * (len(bindings) + 2)
    refs = obj[ctor[4]:ctor[4]+ptr] + bytes(size - ptr)
    sym = 0
    base = None
    while sym < nsyms:
        name, value, sec, _, storage, aux = symbol(sym)
        if storage == 3 and value == 0 and sec in (text_id, ctor_id) and aux and name.rstrip(b"\0") in (b".text", b".ctors"):
            at = symoff + SYMBOL.size * sym
            if sec == text_id:
                base = sym
            struct.pack_into("<8s", obj, at, b".awsh4" if sec == text_id else b".rdata$A")
            struct.pack_into("<IH", obj, at + SYMBOL.size,
                             capacity if sec == text_id else size, 0 if sec == text_id else size // ptr)
        sym += aux + 1
    require(base is not None, "missing partition symbol")
    # A short, C-linkage name avoids changes to the string table. Each
    # reference is resolved normally, including COMDATs and ASLR.
    label = f"aw{slot:05d}"
    new = SYMBOL.pack((("_" if x86 else "") + label).encode(), 0, ctor_id, 0, 2, 0)
    obj[strings:strings] = new
    WORD.pack_into(obj, 12, nsyms + 1)
    ctor[0], ctor[3], ctor[4], ctor[5] = b".rdata$A", size, len(obj), len(obj) + size
    ctor[7], ctor[9] = size // ptr, 0x40400040
    obj += refs
    for i, index in enumerate([init, base, *bindings]):
        obj += RELOC.pack(i * ptr, index, addr)
    for sid in (text_id, ctor_id):
        SECTION.pack_into(obj, HEADER.size + (sid - 1) * SECTION.size, *sections[sid - 1])
    return obj, bytes(code + sites), label, len(code), len(sites) // 8, len(bindings)


def pack(dst, parts, bits, *, zstd_library=None):
    require(bits in (32, 64), "invalid target bitness")
    require(0 < len(parts) < 10000, "invalid number of partitions")
    encode = ZstdEncoder(zstd_library)
    dst.mkdir(parents=True, exist_ok=True)
    # Only publish the linker inputs after all partitions have been encoded.
    with tempfile.TemporaryDirectory(dir=dst) as tmp:
        staging = Path(tmp)
        digest = write_units(staging, parts, bits, staging / "core.aot", encode)
        (staging / "aw_cache.sha256").write_text(digest, encoding="ascii")
        for product in staging.iterdir():
            product.replace(dst / product.name)


def check_unit(path):
    require(re.fullmatch(r".+_(?:part_(?:[0-9]+|[0-9a-f]{4,5})|reloc_[a-fA-F0-9]+(?:_[0-9]+)?)\.cpp\.obj",
                         path.name),
            f"unexpected translation unit {path.name}")


def write_units(dst, parts, bits, cache, encode):
    def members():
        for i, path in enumerate(parts):
            check_unit(path)
            obj, raw, label, size, count, refs = split_unit(path, i, bits)
            yield obj, encode(raw), label, size, count, refs

    return write_members(dst, bits, cache, members())


def write_members(dst, bits, cache, members):
    """Assemble a fresh manifest and payload from ordered linker object / code pairs."""
    declarations, manifest = [], []
    digest = hashlib.sha256()
    with cache.open("wb") as f:
        for i, (obj, packed, label, size, count, refs) in enumerate(members):
            require(label == f"aw{i:05d}", "unexpected partition slot")
            (dst / f"unit{i}.obj").write_bytes(obj)
            f.write(packed)
            digest.update(packed)
            declarations.append(f'extern "C" const std::uintptr_t {label}[];')
            manifest.append(f"    {{{label}, {size}, {count}, {refs}, {len(packed)}}},")
            del obj, packed
        length = f.tell()
    header = "\n".join(declarations + [
        f"static_assert(sizeof(void*) * 8 == {bits});",
        f"static constexpr std::size_t cache_size = {length};",
        "static constexpr unsigned char expected[] = {" + ", ".join(map(str, digest.digest())) + "};",
        "static constexpr Unit units[] = {", *manifest, "};", ""])
    (dst / "aw_cache.inc").write_text(header, encoding="ascii")
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codec", choices=("zstd",), default="zstd")
    parser.add_argument("--zstd-library", type=Path, help="libzstd for the build Python architecture")
    parser.add_argument("--check-codec", action="store_true", help="check the encoder before compiling")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--bits", type=int, choices=(32, 64))
    parser.add_argument("objects", nargs="*", type=Path)
    args = parser.parse_args()
    try:
        if args.check_codec:
            ZstdEncoder(args.zstd_library)(b"AW SH-4")
        else:
            if not (args.out and args.bits and args.objects):
                parser.error("packing requires --out, --bits and translated objects")
            pack(args.out, args.objects, args.bits, zstd_library=args.zstd_library)
    except (OSError, AttributeError, ValueError, struct.error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
