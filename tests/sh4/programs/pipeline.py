"""Generate the small SH-4 timing fixture without a cross assembler."""

import struct
import sys
from pathlib import Path


WORDS = (
    0x6212,  # mov.l @r1,r2
    0x7701,  # add #1,r7
    0x332C,  # add r2,r3
    0xF020,  # fadd fr2,fr0
    0xF040,  # fadd fr4,fr0
    0x4410,  # dt r4
    0x8FF8,  # bf/s back to the load
    0x7501,  # add #1,r5 (delay slot)
    0x000B,  # rts
    0x0009,  # nop
)

if __name__ == "__main__":
    Path(sys.argv[1]).write_bytes(struct.pack("<10H", *WORDS))
