"""Apply the game's verified translation hooks before splitting into compile units."""

import arcade_settings
import cheats
import hud
import map_preload
import maximum_brightness
import p2_60fps
import render_timing
import sprite_draws
import warning_idle


def apply(source: str) -> str:
    abi = '#include "dream/runtime/sh4/abi.h"\n'
    if source.count(abi) != 1:
        raise ValueError("expected one SH-4 ABI include for the game hooks")
    source = source.replace(abi, abi + '#include "game/hooks/runtime.h"\n'
                            '#include "game/hooks/cheats.h"\n'
                            '#include "game/hooks/p2_60fps.h"\n')
    for transform in (warning_idle.guard_idle_calls, hud.apply, arcade_settings.apply, cheats.apply,
                      map_preload.apply, render_timing.apply, sprite_draws.apply, maximum_brightness.apply,
                      p2_60fps.apply):
        source = transform(source)
    return source
