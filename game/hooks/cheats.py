"""Hook ax3001's gameplay decisions, leaving its debug settings and tables untouched."""

import re


def apply(source: str) -> str:
    ns = "::dream::mslug6::cheats::"
    edits = []

    def edit(pc, instruction, old, new):
        marker = f"    // 0x8c{pc}: {instruction}\n"
        start = source.find(marker)
        if start < 0 or source.find(marker, start + 1) != -1:
            raise ValueError(f"expected a unique cheat hook at 0x8c{pc}")
        start += len(marker)
        match = re.match(old, source[start:start + 256])
        if not match:
            raise ValueError(f"unexpected emitted code at 0x8c{pc}")
        edits.append((start, start + match.end(), match.expand(new)))

    def branch(pc, op, target, predicate):
        # Keep the original condition, scheduling, and the guest T register intact.
        original = "c.t" if op == "bt" else "!c.t"
        test = f"{ns}{predicate}"
        condition = f"({test} || !c.t)" if op == "bf" else f"(c.t && !{test})"
        edit(pc, f"{op} 0x8c{target}",
             rf"(    c\.cycles \+= \d+;\n    if )\({re.escape(original)}\)"
             rf"( \{{ c\.cycles \+= 1; goto L_8c{target}; \}})",
             rf"\g<1>{condition}\g<2>")

    # The byte at player + 1 is the controller index. The vehicle routines instead
    # keep their rider number either in a saved argument or in the vehicle work area.
    p = "m.read32(c.r[15] + 12u)"
    arg = "m.read8(c.r[15] + 15u)"
    rider = "m.read16(m.read32(c.r[15] + 12u) + 4u)"
    branch("06bc60", "bt", "06bc68", "freeze_time()")
    branch("0859ee", "bf", "085a40", f"hold_rush(m, {p})")
    branch("085bf4", "bf", "085c06", f"invincible(m.read8({p} + 1u))")
    branch("096486", "bt", "09648c", f"invincible({arg})")
    branch("0a6f14", "bt", "0a6f22", "invincible(m.read16(m.read32(c.r[15] + 4u) + 8u))")

    # Adjust both pickup quantities after the EASY bonus, before inventory dispatch.
    store = "    c.r[0] = static_cast<std::uint32_t>(50);"
    edit("07d540", "mov #50,r0", re.escape(store),
         f"    {ns}scale_ammo_pickup(m, c.r[15]);\n{store}")
    branch("07dffc", "bf", "07e038", f"unlimited_ammo({arg} & 1u)")

    # Player, thrown projectile and vehicle paths have separate consumption and
    # empty-stock guards. Bypass both so unlimited works even at zero grenades.
    branch("07d186", "bf", "07d1be", "unlimited_grenades(m.read8(c.r[15] + 39u))")
    branch("08952c", "bf", "08955a",
           "unlimited_grenades(m.read8(m.read32(c.r[15] + 20u) + 1u))")
    branch("09633e", "bt", "096348", f"unlimited_grenades({arg})")
    branch("09cee8", "bt", "09cf06", f"unlimited_grenades({arg})")
    branch("0a09a6", "bf", "0a09e4", f"unlimited_grenades({rider})")
    branch("0a4266", "bf", "0a42a8", f"unlimited_grenades({rider})")

    # Only scale additions. Respawn, load-state and weapon changes are not pickups.
    for pc, player in (("07da8c", "m.read8(m.read32(c.r[15]) + 1u)"),
                       ("09618c", "m.read8(c.r[15] + 27u)")):
        edit(pc, "add r0,r2", re.escape("    c.r[2] += c.r[0];"),
             f"    c.r[2] = {ns}add_grenades({player}, c.r[2], c.r[0]);")

    chunks = []
    pos = 0
    for start, end, replacement in sorted(edits):
        chunks.extend((source[pos:start], replacement))
        pos = end
    chunks.append(source[pos:])
    return "".join(chunks)
