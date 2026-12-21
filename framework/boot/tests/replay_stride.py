"""Optional GPU check for a render-to-texture pass followed by a strided draw."""

import argparse
from pathlib import Path
from struct import pack
import subprocess
import tempfile


def stream(textured):
    words = bytearray()

    def quad(top, bottom, colour):
        # Opaque strip. The second pass uses a 1024x512 linear ARGB4444
        # texture at 0x100000, with StrideSel and a 640-pixel source pitch.
        words.extend(pack("<8I", 0x80000008 if textured else 0x80000000, 0xE0000000,
                          0x2081803E, 0x16020000 if textured else 0, 0, 0, 0, 0))
        for x, y in ((0, top), (640, top), (0, bottom), (640, bottom)):
            end = x == 640 and y == bottom
            words.extend(pack("<I5fII", 0xF0000000 if end else 0xE0000000,
                              x, y, 1, x / 1024, y / 512, colour, 0))

    if textured:
        quad(0, 480, 0xFFFFFFFF)
    else:
        quad(0, 160, 0xFFFF0000)
        quad(160, 320, 0xFF00FF00)
        quad(320, 480, 0xFF0000FF)
    return words + bytes(32)


def fixture(path):
    with path.open("wb") as out:
        out.write(pack("<8sQI", b"AWSEQ001", 123, 2))
        for index in range(2):
            ta = stream(index == 1)
            regs = [0] * 2048
            regs[0x48 // 4] = 2  # ARGB4444
            regs[0x60 // 4] = 0 if index else 0x1100000
            regs[0x4C // 4] = 160  # 1280 bytes in 8-byte units
            regs[0x68 // 4] = 639 << 16
            regs[0x6C // 4] = 479 << 16
            regs[0xE4 // 4] = 20  # TEXT_CONTROL in 32-pixel units
            out.write(pack("<QI2048I", index + 1, len(ta) // 4, *regs))
            out.write(ta)
            out.write(pack("<I", 2048) if index else bytes(8388608))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("backends", nargs="+", choices=("dx11", "vulkan", "dx9", "opengl"))
    args = parser.parse_args()
    expected = b"P6\n640 480\n255\n" + b"".join(
        bytes(rgb) * (640 * 160) for rgb in ((255, 0, 0), (0, 255, 0), (0, 0, 255)))
    with tempfile.TemporaryDirectory() as work:
        capture = Path(work) / "stride.awseq"
        fixture(capture)
        for api in args.backends:
            subprocess.run([args.executable.resolve(), capture, "--out", Path(work) / api,
                            "--backend", api], check=True, timeout=60)
            for suffix in ("000-rtt", "001-frame"):
                if (Path(work) / f"{api}-{suffix}.ppm").read_bytes() != expected:
                    raise RuntimeError(f"{api} {suffix} differs from the three expected bands")
            print(f"PASS {api} RTT and strided sampling")


if __name__ == "__main__":
    main()
