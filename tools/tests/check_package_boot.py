"""Check a trusted AOT build before the packager creates any output."""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def check(exe: Path, name: str, game: str, arch: str, mode: str) -> None:
    if not re.fullmatch(r"[A-Za-z0-9_-]+\.exe", name):
        raise ValueError("expected a launcher filename")
    with tempfile.TemporaryDirectory(prefix="aw-package-") as tmp:
        work = Path(tmp)
        app = work / "app"
        (app / "data").mkdir(parents=True)
        boot = app / name
        shutil.copyfile(exe, boot)
        for library in ("framework.dll", "SDL3.dll"):
            shutil.copyfile(exe.parent / library, app / library)
        if mode == "external":
            shutil.copyfile(exe.parent / "data/core.aot", app / "data/core.aot")

        # Capture both streams even from a GUI executable. Only the release
        # files are available beside it, never the build's profile or saves.
        def run(option: str):
            result = subprocess.run(
                [boot, option], cwd=work, env=dict(os.environ, TEMP=tmp, TMP=tmp),
                stdin=subprocess.DEVNULL, capture_output=True, timeout=30,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            if result.returncode:
                raise RuntimeError(f"{option} failed ({result.returncode}): "
                                   f"{result.stderr.decode(errors='replace').strip()}")
            return result

        info = run("--framework-info").stdout.decode("ascii")
        fields = dict(item.split("=", 1) for item in info.split())
        expected = dict(abi="1", size="312", game=game, arch=arch, mode=mode)
        if not expected.items() <= fields.items() or fields.get("drivers") not in ("1", "3"):
            raise RuntimeError(f"Expected boot driver with {expected}, got {fields}")

        # Metadata still uses v1. Exercise the actual startup ABI and core,
        # then distinguish the offline launcher from a renamed LAN executable.
        timing = run("--aot-probe").stderr
        if b"AOT read=" not in timing or b"total=" not in timing:
            raise RuntimeError("--aot-probe did not report a completed core load")
        if b"--config GAME.toml" not in run("--help").stdout:
            raise RuntimeError("Expected the boot launcher, not the LAN driver")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("name")
    parser.add_argument("game")
    parser.add_argument("arch", choices=("x86", "x64"))
    parser.add_argument("mode", choices=("embedded", "external"))
    args = parser.parse_args()
    try:
        check(args.exe, args.name, args.game, args.arch, args.mode)
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as exc:
        raise SystemExit(f"AOT package check failed: {exc}") from exc
