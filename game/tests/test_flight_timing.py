"""Synthetic task graphs. No dependency on weapon IDs or game addresses."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import flight_timing as ft


class FlightTimingTests(unittest.TestCase):
    def test_delayed_return_belongs_to_next_state(self):
        calls = {"exit": [ft._RELEASE, "effect"], "live": [ft._MOVE, ft._RELEASE]}
        step = [ft._CONTACT, ft._MOVE, ft._PLAY, ft._CONTACT]
        self.assertTrue(ft.deferred_release(step, "exit", calls))
        self.assertFalse(ft.deferred_release(step + ["exit"], "exit", calls))
        self.assertFalse(ft.deferred_release(step, "live", calls))
        self.assertFalse(ft.deferred_release([ft._PLAY], "exit", calls))

    def test_ground_selection_excludes_flag_read(self):
        prefix = ["mov.l @(8,r15),r0", "mov #36,r1", "mov.b @(r0,r1),r0", "extu.b r0,r0",
                  "tst #128,r0", "bt 0x8c002040"]
        body = "".join(f"    // 0x{0x8c002000+i*2:08x}: {op}\n" for i, op in enumerate(prefix))
        body += "    c.cycles += 4;\n    if (c.t) { goto L_8c002040; }\n"
        for i in range(2):
            body += (f"    c.r[3] = 0x8c00400{i}u;\n"
                     f"    // 0x8c00202{i}: mov.l r3,@(8,r2)\n"
                     "    m.write32(c.r[2] + 8u, c.r[3]);\n")
        body += "    // 0x8c002040: nop\n"
        ins = list(ft._INS.finditer(body))
        stores = list(ft._SET.finditer(body))
        self.assertEqual(list(ft.landing_sites(ins, stores)), [ins[5]])
        self.assertEqual(list(ft.landing_sites(ins, stores[:1])), [])

    def test_discrete_setup_only(self):
        calls = {
            "entry": ["allocate", "setup"], "setup": ["init"],
            "immediate": ["init", "move"], "move": [ft._MOVE, ft._CONTACT],
            "collides": [ft._CONTACT, "setup"], "bifurcate": [],
            "cosmetic": [], "draw": [ft._MOVE],
        }
        stores = {name: [] for name in calls}
        stores.update(setup=[None, "move"], immediate=["move"],
                      bifurcate=["move", "draw"], cosmetic=["draw"])
        setup, rearm = ft.classify(calls, stores)
        self.assertEqual(setup, {"entry", "setup"})
        self.assertFalse(rearm)

    def test_repeat_only_pure_rearm_tail(self):
        calls = {"move": [ft._MOVE, ft._PLAY, "check"], "impulse": ["random", "tail"],
                 "tail": [ft._POSE, ft._PLAY, "check"], "check": [ft._CONTACT]}
        stores = {"move": ["impulse"], "impulse": [], "tail": ["move"], "check": []}
        self.assertEqual(ft.classify(calls, stores), (set(), {"tail": "move"}))
        for invalid in ("random", ft._MOVE, "emit"):
            calls["tail"].insert(1, invalid)
            self.assertFalse(ft.classify(calls, stores)[1])
            calls["tail"].pop(1)
        stores["move"].clear()
        self.assertFalse(ft.classify(calls, stores)[1])


if __name__ == "__main__":
    unittest.main()
