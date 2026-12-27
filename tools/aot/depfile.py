"""Adapt MinGW GCC dependency paths to the code page used by ANSI Ninja."""
from pathlib import Path
import subprocess
import sys


def convert(data, encoding):
    if data.isascii():
        return data
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        # Older compilers can already emit native-code-page dependency files.
        return data
    native = text.encode(encoding)
    if native.decode(encoding) != text:
        raise ValueError("dependency path not representable by this Ninja; use an ASCII build path")
    return native


def main(command):
    status = subprocess.call(command)
    if status == 0 and "-MF" in command:
        path = Path(command[command.index("-MF") + 1])
        data = path.read_bytes()
        converted = convert(data, "mbcs")
        if converted != data:
            path.write_bytes(converted)
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
