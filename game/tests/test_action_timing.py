"""Test the P3-G translation rules without MS6 assets or generated code."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "hooks"))
import action_timing as actions


def call(name):
    return f"        c.pc = 0x8c000010u; {name}(c, m);\n"


STORE = """    c.r[2] = 0x8c111111u;
    // 0x8c000014: mov.l r2,@(8,r3)
    m.write32(c.r[3] + 8u, c.r[2]);
"""
EXIT = """L_8c000020:
    // 0x8c000020: add #8,r15
    c.r[15] += 8u;
    // 0x8c000022: lds.l @r15+,pr
    c.pr = m.read32(c.r[15]); c.r[15] += 4;
    // 0x8c000024: rts
"""
CHAIN = ["follow", actions._PLAY]


def transitions(before="", after="", continuation=CHAIN, offset=4):
    body = (before + "    m.write32(c.r[15] + 4u, c.r[4]);\n" + call(CHAIN[0])
            + f"    c.r[4] = m.read32(c.r[15] + {offset}u);\n"
            + call(CHAIN[1]) + STORE + after + EXIT)
    seq = [m[2] for m in actions._CALL.finditer(body)]
    setup = {"8c111111": ("setup_action", continuation)}
    return list(actions._transitions(body, seq, {actions._PLAY}, setup))


class TestActionTiming(unittest.TestCase):
    def test_delayed_self_transition(self):
        [(store, vm, exit_label)] = transitions()
        self.assertEqual(store[2], "8c111111")
        self.assertEqual(vm[2], actions._PLAY)
        self.assertEqual(exit_label, "L_8c000020")

    def test_immediate_or_different_motion(self):
        self.assertEqual(transitions(after=call("setup_action")), [])
        self.assertEqual(transitions(continuation=["move", actions._PLAY]), [])
        self.assertEqual(transitions(after=EXIT), [])

    def test_prefix_must_be_straight_line_without_field_stores(self):
        self.assertEqual(transitions(offset=8), [])
        self.assertEqual(transitions(before="    // 0x8c000000: bt 0x8c000010\n"), [])
        self.assertEqual(transitions(before="    m.write16(c.r[2], 0);\n"), [])
        self.assertEqual(transitions(before="    call_indirect(c, m, target);\n"), [])

    def test_only_checked_results(self):
        test = ("\n    }\nL_8c000014:;\n    // 0x8c000014: tst r0,r0\n"
                "    c.t = (c.r[0] & c.r[0]) == 0;\n    // 0x8c000016: bt 0x8c000020\n")
        self.assertTrue(actions._TEST.match(test))
        self.assertFalse(actions._TEST.match(test.replace("r0,r0", "r3,r3")))
        self.assertFalse(actions._TEST.match(test.replace("bt ", "bra ")))


if __name__ == "__main__":
    unittest.main()
