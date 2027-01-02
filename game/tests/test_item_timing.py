"""Check the item pass on synthetic counter, reload and phase operations."""
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import task_timing as timing


PICKUP = """    // 0x8c0b892a: add #-1,r2
    c.r[2] += static_cast<std::uint32_t>((-1));
    // 0x8c0b892c: mov.b r2,@(r0,r3)
    m.write8(c.r[3] + c.r[0], static_cast<std::uint8_t>(c.r[2]));
"""
CHAIN = """    // 0x8c0b7fb8: mov.b r2,@r3
    m.write8(c.r[3], static_cast<std::uint8_t>(c.r[2]));
    // 0x8c0b8c8c: add #-1,r3
    c.r[3] += static_cast<std::uint32_t>((-1));
    // 0x8c0b8c8e: mov.b r3,@r1
    m.write8(c.r[1], static_cast<std::uint8_t>(c.r[3]));
"""
ROTATE = """    // 0x8c0bd866: bt 0x8c0bd8bc
    c.cycles += 16;
    if (c.t) { c.cycles += 1; goto L_8c0bd8bc; }
"""


def apply(fragment):
    timers = [x for x in timing._ITEM_DECREMENTS if x[-1] in ("Pickup", "Chain")]
    resets = [x for x in timing._ITEM_RELOADS if x[-1] == "Chain"]
    branches = [x for x in timing._ITEM_BRANCHES if x[-1] == "Rotation"]
    with patch.multiple(timing, _ITEM_DECREMENTS=timers, _ITEM_RELOADS=resets,
                        _ITEM_BRANCHES=branches, _ITEM_SUMS=[]):
        return timing.item_clocks(fragment, "p2::")


class TestItemTiming(unittest.TestCase):
    def test_gates_only_the_timer_and_preserves_other_stores(self):
        quantity = PICKUP.replace("892a", "bd7a").replace("892c", "bd7c")
        text = apply(PICKUP * 2 + CHAIN + ROTATE + quantity)
        self.assertEqual(text.count("hold_item_clock(m.read32(c.r[15] + 8u), p2::ItemClock::Pickup)"), 2)
        self.assertEqual(text.count("m.write8("), 5)
        self.assertTrue(text.endswith(quantity))
        self.assertIn("reset_item_clock(c.r[3], p2::ItemClock::Chain)", text)
        self.assertIn("hold_item_clock(c.r[1], p2::ItemClock::Chain)", text)
        self.assertIn("if (!c.t && p2::hold_item_clock(", text)
        self.assertIn("ItemClock::Rotation)) c.t = true;", text)

    def test_rejects_missing_duplicate_and_changed_sites(self):
        for fragment in (PICKUP, PICKUP * 3, PICKUP + PICKUP.replace("mov.b", "mov.w")):
            with self.assertRaisesRegex(ValueError, "P3-K"):
                apply(fragment + CHAIN + ROTATE)

    def test_spin_shares_ground_clock_without_gating_position(self):
        sums = [x for x in timing._ITEM_SUMS if x[0] == 0x96a0]
        branches = [x for x in timing._ITEM_BRANCHES if x[0] == 0xc070]
        sample = """    // 0x8c0bc070: bt 0x8c0bc0a6
    c.cycles += 7;
    if (c.t) { c.cycles += 1; goto L_8c0bc0a6; }
    // 0x8c0b96a0: add r3,r1
    c.r[1] += c.r[3];
    // 0x8c0b96a2: mov.w r1,@(r0,r2)
"""
        with patch.multiple(timing, _ITEM_DECREMENTS=[], _ITEM_RELOADS=[],
                            _ITEM_BRANCHES=branches, _ITEM_SUMS=sums):
            text = timing.item_clocks(sample, "p2::")
            self.assertEqual(text.count("ItemClock::Spin"), 2)
            self.assertIn("if (!c.t && p2::hold_item_clock(m.read32(c.r[15] + 8u)", text)
            self.assertIn("if (!p2::hold_item_clock(m.read32(c.r[15] + 16u)", text)
            with self.assertRaisesRegex(ValueError, "P3-K"):
                timing.item_clocks(sample.replace("+= 7", "+= 8"), "p2::")
