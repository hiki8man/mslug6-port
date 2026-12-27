"""Run the translator and apply the selected project's optional hook before splitting."""

import argparse
from pathlib import Path
import runpy
import subprocess
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from split_generated_unit import split
from awtool.cartridge import validate_id


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--translator", required=True, type=Path)
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--id", required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--parts", type=int, default=1)
    parser.add_argument("--hook", type=Path)
    parser.add_argument("--candidates", type=Path)
    parser.add_argument("--hle-defs", type=Path)
    parser.add_argument("--hle-namespace")
    args = parser.parse_args()
    validate_id(args.id)
    command = [args.translator, "game", "--config", args.config, "--out-dir", args.out]
    if args.candidates:
        command.extend(["--candidates", args.candidates])
    if args.hle_defs:
        command.extend(["--hle-defs", args.hle_defs, "--hle-namespace", args.hle_namespace])
    args.out.mkdir(parents=True, exist_ok=True)
    subprocess.run(command, check=True)
    transform = None
    if args.hook:
        sys.path.insert(0, str(args.hook.parent))
        transform = runpy.run_path(str(args.hook))["apply"]
    split(args.out / f"{args.id}.cpp", args.out / f"{args.id}_part", args.parts, transform)


if __name__ == "__main__":
    main()
