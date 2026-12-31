"""Synthetic destructive reads, a write-triggered DMA and a store-queue flush."""

import struct
import sys
from pathlib import Path


WORDS = (
    0x6042,  # mov.l @r4,r0
    0x2502,  # mov.l r0,@r5
    0x6172,  # mov.l @r7,r1
    0x2612,  # mov.l r1,@r6
    0x0683,  # pref @r6
    0x6242,  # mov.l @r4,r2
    0x000B,  # rts
    0x0009,  # nop
    0xF248,  # fmov @r4,fr2
    0xF52A,  # fmov fr2,@r5
    0x000B,  # rts
    0x0009,  # nop
)


if __name__ == "__main__":
    Path(sys.argv[1]).write_bytes(struct.pack(f"<{len(WORDS)}H", *WORDS))
