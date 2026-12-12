"""Create or configure the single game in an Atomiswave project."""

import argparse
from pathlib import Path
import sys

TOOLS = Path(__file__).resolve().parents[1]
if __package__ in (None, ""):
    sys.path.insert(0, str(TOOLS))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    init = commands.add_parser("init", help="create an adapter in an empty game/ directory")
    init.add_argument("--root", type=Path, default=TOOLS.parent)
    init.add_argument("--id", required=True)
    init.add_argument("--cartridge", type=Path, required=True)
    init.add_argument("--roms", type=Path)
    init.add_argument("--entry", type=lambda v: int(v, 0))
    init.add_argument("--load-address", type=lambda v: int(v, 0))
    init.add_argument("--title")
    init.add_argument("--region", default="JP")
    profile = commands.add_parser("configure", help="generate build metadata without a dump")
    profile.add_argument("--root", type=Path, default=TOOLS.parent)
    profile.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        if args.command == "init":
            from awtool.init import init_project
            init_project(args.root, args.id, args.cartridge, args.roms, entry=args.entry,
                         load_address=args.load_address, title=args.title, region=args.region)
        else:
            from awtool.project import configure
            configure(args.root, args.out)
    except (OSError, ValueError, KeyError, TypeError, RuntimeError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
