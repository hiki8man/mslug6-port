"""Specialize final SH-4 function bodies after the game's native hooks have run."""

import re


# Only the emitter's two internal bodies. Keep the public HLE/replay wrapper,
# registration table and original resume ABI shared by both host versions.
_BODY = re.compile(
    r"^static void (?P<name>\w+__(?:resume|fp0))"
    r"(?P<args>\(Ctx& c, Memory& m(?:, std::uint32_t resume_pc)?\)) \{\n"
    r"(?P<code>.*?)^\}$", re.MULTILINE | re.DOTALL)
_CALL = re.compile(r"\bfp::fmac\(")
_REGISTER = "    Registrar() { register_functions("


def specialize(source):
    """Produce one CPU selection per partition, before exposing any guest entry."""
    if "fp::fmac(" not in source:
        return source
    bindings = []

    def clone(match):
        name, args, code = match.group("name", "args", "code")
        hardware, count = _CALL.subn("fp::fmac_fma3(", code)
        if not count:
            return match.group()
        params = "c, m, resume_pc" if name.endswith("__resume") else "c, m"
        bindings.append(f"            {name}_entry = &{name}_fma3;\n")
        return (f"static void {name}_soft{args} {{\n{code}}}\n"
                f"static auto {name}_entry = &{name}_soft;\n"
                "#if DREAM_SH4_FMA3_AVAILABLE\n"
                f"DREAM_SH4_FMA3_TARGET static void {name}_fma3{args} {{\n{hardware}}}\n"
                "#endif\n"
                f"static DREAM_SH4_FMAC_INLINE void {name}{args} {{ {name}_entry({params}); }}")

    source = _BODY.sub(clone, source)
    if not bindings:
        return source
    if source.count(_REGISTER) != 1:
        raise ValueError("expected one translated function registrar for FMAC selection")
    # AOT packs a single constructor per partition. Bind only its own local
    # bodies and leave the table, direct calls and resume routes pointing at
    # their common wrappers. No CPU state enters a guest snapshot.
    init = ("    Registrar() {\n"
            "#if DREAM_SH4_FMA3_AVAILABLE\n"
            "        if (fp::has_fma3()) {\n" + "".join(bindings) +
            "        }\n"
            "#endif\n"
            "        register_functions(")
    return ('#include "dream/runtime/sh4/math/fmac_fma3.h"\n' +
            source.replace(_REGISTER, init))
