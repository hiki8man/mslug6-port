#!/usr/bin/env python3
"""Atomiswave ROM board cipher (MAME awboard.cpp / Flycast awcartridge.cpp), numpy version.

The cipher is table based and address dependent on the low 16 bits of the *word*
address, so every ROM image can be processed with base_word=0 as long as its
region offset is 128 KiB aligned (all Atomiswave chips are).

usage:
  python awdec.py decrypt <in> <out> --key 0x82 [--base-word 0]
  python awdec.py header <fmem1.dec>
"""
import argparse
import hashlib
import pathlib
import sys

import numpy as np

PERMUTATION_TABLE = [
    [14, 1, 11, 15, 7, 3, 8, 13, 0, 4, 2, 12, 6, 10, 5, 9],
    [8, 10, 1, 3, 7, 4, 11, 2, 5, 15, 6, 0, 12, 13, 9, 14],
    [4, 5, 9, 6, 1, 13, 7, 11, 10, 0, 14, 12, 8, 15, 2, 3],
    [12, 7, 11, 2, 0, 5, 15, 6, 1, 8, 14, 4, 9, 13, 3, 10],
]

SBOXES_TABLE = [
    ([11, 8, 6, 25, 2, 7, 23, 28, 5, 10, 21, 20, 1, 26, 17, 19, 14, 27, 22, 30, 15, 4, 9, 24, 31, 3, 16, 12, 0, 18, 29, 13],
     [13, 5, 9, 6, 4, 2, 11, 10, 12, 0, 8, 1, 3, 14, 15, 7],
     [1, 13, 11, 3, 8, 7, 9, 10, 12, 15, 4, 14, 0, 5, 6, 2],
     [3, 0, 5, 6, 2, 4, 1, 7]),
    ([9, 15, 28, 7, 13, 24, 2, 23, 21, 1, 22, 16, 18, 8, 17, 31, 27, 6, 30, 12, 4, 20, 5, 19, 0, 25, 3, 29, 10, 14, 11, 26],
     [5, 2, 13, 11, 8, 6, 12, 1, 4, 3, 0, 10, 14, 15, 7, 9],
     [11, 6, 10, 0, 12, 1, 8, 14, 2, 9, 13, 3, 7, 4, 15, 5],
     [1, 5, 6, 2, 4, 7, 3, 0]),
    ([17, 25, 29, 27, 5, 11, 10, 21, 2, 8, 13, 0, 30, 3, 14, 16, 22, 1, 7, 15, 31, 18, 4, 20, 9, 19, 26, 24, 23, 28, 12, 6],
     [15, 3, 2, 11, 7, 14, 6, 12, 1, 13, 0, 8, 9, 4, 10, 5],
     [6, 12, 5, 7, 4, 8, 2, 3, 1, 14, 13, 11, 9, 10, 0, 15],
     [5, 1, 0, 3, 4, 6, 2, 7]),
    ([7, 21, 9, 20, 10, 28, 31, 11, 16, 15, 14, 30, 27, 23, 5, 25, 0, 22, 24, 2, 6, 17, 3, 18, 4, 12, 13, 19, 26, 1, 29, 8],
     [10, 6, 5, 1, 13, 0, 9, 2, 15, 14, 7, 11, 8, 3, 12, 4],
     [8, 6, 15, 13, 2, 7, 1, 3, 11, 0, 14, 10, 4, 5, 12, 9],
     [6, 5, 4, 1, 0, 2, 3, 7]),
]

# MAME marks 1, 6, 12, 14 and 15 as -1 (unused); a key using them is invalid.
XOR_TABLE = [0x0000, None, 0x97CF, 0x4BE3, 0x2255, 0x8DD6, None, 0xC6A2,
             0xA1E8, 0xB3BF, 0x3B1A, 0x547A, None, 0x935F, None, None]

ADDR_SWAP_VEC = [13, 5, 2, 14, 10, 9, 4, 15, 11, 6, 1, 12, 8, 7, 3, 0]

ALL16 = np.arange(65536, dtype=np.uint16)


def bitswap16(values, vec):
    out = np.zeros(values.shape, dtype=np.uint16)
    for i in range(16):
        out |= (((values >> np.uint16(vec[i])) & np.uint16(1)) << np.uint16(15 - i))
    return out


class AWCipher:
    def __init__(self, key):
        key &= 0xFF
        if XOR_TABLE[key & 0xF] is None:
            raise ValueError(f"key {key:#04x} uses an unused XOR slot")
        self.key = key
        self.xor_val = XOR_TABLE[key & 0xF]
        pbox = PERMUTATION_TABLE[key >> 6]
        s0, s1, s2, s3 = SBOXES_TABLE[(key >> 4) & 3]
        self.s0 = np.array(s0, dtype=np.uint16)
        self.s1 = np.array(s1, dtype=np.uint16)
        self.s2 = np.array(s2, dtype=np.uint16)
        self.s3 = np.array(s3, dtype=np.uint16)
        text_vec = [pbox[15 - i] for i in range(16)]
        self.text_lut = bitswap16(ALL16, text_vec)
        self.addr_lut = bitswap16(ALL16, ADDR_SWAP_VEC)

    def decrypt_words(self, words, base_word=0):
        n = words.shape[0]
        addr = (np.uint32(base_word) + np.arange(n, dtype=np.uint32)) & 0xFFFF
        aux = self.text_lut[words] ^ self.addr_lut[addr.astype(np.uint16)]
        out = ((self.s3[(aux >> np.uint16(13))] << np.uint16(13)) |
               (self.s2[((aux >> np.uint16(9)) & np.uint16(0xF))] << np.uint16(9)) |
               (self.s1[((aux >> np.uint16(5)) & np.uint16(0xF))] << np.uint16(5)) |
               self.s0[aux & np.uint16(0x1F)])
        return out ^ np.uint16(self.xor_val)

    def decrypt_bytes(self, data, base_word=0):
        even = len(data) & ~1
        words = np.frombuffer(data[:even], dtype="<u2")
        return self.decrypt_words(words, base_word).tobytes() + data[even:]

    # scalar reference, used by --self-test
    def decrypt_word(self, cipher, address):
        pbox = PERMUTATION_TABLE[self.key >> 6]
        text_vec = [pbox[15 - i] for i in range(16)]
        aux = 0
        for i in range(16):
            aux |= ((cipher >> text_vec[i]) & 1) << (15 - i)
        a = 0
        for i in range(16):
            a |= ((address >> ADDR_SWAP_VEC[i]) & 1) << (15 - i)
        aux ^= a
        s0, s1, s2, s3 = SBOXES_TABLE[(self.key >> 4) & 3]
        return ((s3[aux >> 13] << 13) | (s2[(aux >> 9) & 0xF] << 9) |
                (s1[(aux >> 5) & 0xF] << 5) | s0[aux & 0x1F]) ^ self.xor_val


def self_test(key):
    import random
    c = AWCipher(key)
    rng = random.Random(1234)
    probes = [(rng.randrange(65536), rng.randrange(65536)) for _ in range(2000)]
    words = np.array([p[0] for p in probes], dtype=np.uint16)
    for (cipher, address), got in zip(probes, c.decrypt_words(words, 0)):
        # decrypt_words applies a running address; check the ones at their own offset instead
        pass
    bad = 0
    for cipher, address in probes:
        expect = c.decrypt_word(cipher, address)
        got = int(c.decrypt_words(np.array([cipher], dtype=np.uint16), address)[0])
        if expect != got:
            bad += 1
    print(f"self-test key={key:#04x}: {'OK' if bad == 0 else f'{bad} MISMATCH'}")
    return bad == 0


def show_header(path):
    data = pathlib.Path(path).read_bytes()
    print(f"file      : {path}  ({len(data):#x} bytes)")
    print(f"sha256    : {hashlib.sha256(data).hexdigest()}")
    print(f"system    : {data[0x00:0x10].decode('ascii', 'replace')!r}")
    print(f"publisher : {data[0x10:0x20].decode('ascii', 'replace')!r}")
    print(f"title     : {data[0x30:0x50].decode('ascii', 'replace')!r}")
    print(f"date      : {data[0x50:0x58].decode('ascii', 'replace')!r}")
    mpr = int.from_bytes(data[0x58:0x5C], "little")
    load_off = int.from_bytes(data[0x60:0x64], "little")
    game_pc = int.from_bytes(data[0x64:0x68], "little")
    size = int.from_bytes(data[0x68:0x6C], "little")
    test_pc = int.from_bytes(data[0x6C:0x70], "little")
    print(f"mpr_offset: {mpr:#010x}")
    print(f"load_off  : {load_off:#010x}")
    print(f"gamePC    : {game_pc:#010x}")
    print(f"size      : {size:#010x} ({size})")
    print(f"testPC    : {test_pc:#010x}")


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("decrypt")
    d.add_argument("src")
    d.add_argument("dst")
    d.add_argument("--key", help="board key (default: game/cartridge.toml)")
    d.add_argument("--base-word", default="0")
    h = sub.add_parser("header")
    h.add_argument("src")
    s = sub.add_parser("self-test")
    s.add_argument("--key", default="0x82")
    args = ap.parse_args()

    if args.cmd == "self-test":
        return 0 if self_test(int(args.key, 0)) else 1
    if args.cmd == "header":
        show_header(args.src)
        return 0

    if args.key is None:
        from awtool.cartridge import load_cartridge
        key = load_cartridge(pathlib.Path(__file__).resolve().parents[1] / "game/cartridge.toml")["key"]
    else:
        key = int(args.key, 0)
    cipher = AWCipher(key)
    data = pathlib.Path(args.src).read_bytes()
    out = cipher.decrypt_bytes(data, int(args.base_word, 0))
    pathlib.Path(args.dst).write_bytes(out)
    print(f"{args.dst}: {len(out)} bytes, key {key:#04x}, sha256 {hashlib.sha256(out).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
