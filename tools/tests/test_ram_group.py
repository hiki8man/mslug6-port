"""Synthetic dream-translate fragments. No cartridge data required."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ram_group import transform


def emit(*instructions):
    return "".join(f"    // 0x{0x1000 + 2*i:08x}: {op}\n    {code}\n"
                   for i, (op, code) in enumerate(instructions))


LOAD = ("mov.l @(4,r5),r2", "c.r[2] = m.read32(c.r[5] + 4u);")
STORE = ("mov.l r2,@(4,r5)", "m.write32(c.r[5] + 4u, c.r[2]);")
ADD = ("add #1,r2", "c.r[2] += static_cast<std::uint32_t>(1);")
SHIFT = ("shll r2", "c.t = c.r[2] >> 31; c.r[2] <<= 1;")
READ_BYTE = ("mov.b @r5,r0",
             "c.r[0] = static_cast<std::uint32_t>(static_cast<std::int32_t>("
             "static_cast<std::int8_t>(m.read8(c.r[5]))));")
WRITE_WORD = ("mov.w r0,@(6,r5)", "m.write16(c.r[5] + 6u, static_cast<std::uint16_t>(c.r[0]));")


class TestRamGroup(unittest.TestCase):
    def test_overlapping_widths_are_issued_in_guest_order(self):
        source = emit(READ_BYTE, WRITE_WORD, LOAD, SHIFT, STORE, ADD)
        text, count = transform(source)
        self.assertEqual(count, 1)
        fast, slow = text.split("    } else {\n")
        self.assertIn("m.ram_group<8, 4, true>(c.r[5])", fast)
        self.assertIn("static_cast<std::int8_t>(m.group_read<std::uint8_t>(aw_ram))", fast)
        self.assertIn("m.group_write<std::uint16_t>(aw_ram + 6u, "
                      "static_cast<std::uint16_t>(c.r[0]))", fast)
        order = [fast.index(token) for token in (
            "group_read<std::uint8_t>", "group_write<std::uint16_t>",
            "group_read<std::uint32_t>", SHIFT[1], "group_write<std::uint32_t>")]
        self.assertEqual(order, sorted(order))
        self.assertEqual(slow.replace("        ", "    ").replace("    }\n", ""), source)
        self.assertEqual(text.count(ADD[1]), 1)
        self.assertEqual(transform(text), (text, 0))

    def test_final_load_can_replace_base_but_nothing_can_follow_it(self):
        last = ("mov.l @(60,r5),r5", "c.r[5] = m.read32(c.r[5] + 60u);")
        source = emit(LOAD, last, STORE)
        text, count = transform(source)
        self.assertEqual(count, 1)
        self.assertIn("m.ram_group<64, 4, false>(c.r[5])", text)
        self.assertIn("c.r[5] = m.group_read<std::uint32_t>(aw_ram + 60u);", text)
        self.assertTrue(text.endswith(STORE[1] + "\n"))
        self.assertNotIn("group_write", text)
        self.assertEqual(transform(emit(last, STORE))[1], 0)

    def test_memory_and_control_flow_barriers(self):
        for middle in (
            ("mov r0,r5", "c.r[5] = c.r[0];"),
            ("shll r5", "c.t = c.r[5] >> 31; c.r[5] <<= 1;"),
            ("mov.l @r7,r4", "c.r[4] = m.read32(c.r[7]);"),
            ("mov.l @r5+,r4", "c.r[4] = m.read32(c.r[5]); c.r[5] += 4;"),
            ("mov.l @(r0,r5),r2", "c.r[2] = m.read32(c.r[5] + c.r[0]);"),
            ("mov.l r2,@-r5", "c.r[5] -= 4; m.write32(c.r[5], c.r[2]);"),
            ("mov r2,r4 (delay slot)", "c.r[4] = c.r[2];"),
            (ADD[0], ADD[1] + " side_effect(c, m);"),
            (ADD[0], "c.r[2] = read_sr(c);"),
        ):
            with self.subTest(middle=middle):
                source = emit(LOAD, middle, STORE)
                self.assertEqual(transform(source), (source, 0))
        for barrier in ("L_00001002:\n", "    c.cycles += 2;\n", "    deliver_irq(c, m);\n",
                        "    // block 0x00001002\n", "    ::game::hook(c, m);\n"):
            source = emit(LOAD, STORE).replace("    // 0x00001002", barrier + "    // 0x00001002")
            self.assertEqual(transform(source), (source, 0))

    def test_unrecognized_accesses_fail_closed(self):
        source = emit(LOAD, STORE)
        for before, after in (
            ("1002", "1004"), ("4,r5", "4,r9"), ("4u", "8u"), ("mov.l", "mov.w"),
            ("m.read32", "m.code32"), ("m.write32", "watch(); m.write32"),
            ("r2,@(4,r5)", "r2,@(4,r5) (delay slot)"),
        ):
            self.assertIn(before, source)
            changed = source.replace(before, after)
            self.assertEqual(transform(changed), (changed, 0))
        for offset in (2, 64):
            changed = source.replace("(4,", f"({offset},").replace("4u", f"{offset}u")
            self.assertEqual(transform(changed), (changed, 0))

    def test_options_and_adjacent_groups(self):
        source = emit(LOAD, READ_BYTE, WRITE_WORD, STORE)
        self.assertEqual(transform(source, enabled=False), (source, 0))
        self.assertEqual(transform(source, minimum=5), (source, 0))
        with self.assertRaises(ValueError):
            transform(source, minimum=1)
        text, count = transform(source, reads_only=True)
        self.assertEqual(count, 1)
        self.assertIn("m.ram_group<8, 4, false>", text)
        self.assertNotIn("group_write", text)
        self.assertEqual(transform(source, pure_only=True)[1], 2)
        self.assertEqual(transform(emit(LOAD, ADD, READ_BYTE), pure_only=True)[1], 0)
        self.assertEqual(transform(emit(LOAD, ADD, STORE))[1], 1)
