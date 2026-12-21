"""Compare two real loopback peers against the unpredicted input stream."""

import argparse
import contextlib
import re
import runpy
import socket
import subprocess
import tempfile
from pathlib import Path

from network_sim import add_network_options, check_network, network_options


def free_pair():
    for _ in range(32):
        with socket.socket(type=socket.SOCK_DGRAM) as a, socket.socket(type=socket.SOCK_DGRAM) as b:
            a.bind(("127.0.0.1", 0))
            port = a.getsockname()[1]
            if port < 65535:
                try:
                    b.bind(("127.0.0.1", port + 1))
                except OSError:
                    continue
                return str(port)
    raise RuntimeError("no free local UDP pair")


def main():
    root = Path(__file__).resolve().parents[3]
    checks = root / "game/tests/netplay_log.py"
    game = runpy.run_path(str(checks)) if checks.is_file() else {}
    parser = argparse.ArgumentParser()
    parser.add_argument("executable", type=Path)
    parser.add_argument("--start", type=int, default=game.get("LOOPBACK_START"),
                        help="override the game's loopback start VBlank")
    parser.add_argument("--steps", type=int, default=120)
    add_network_options(parser)
    parser.add_argument("--d1", type=int, default=2)
    parser.add_argument("--d2", type=int, default=2)
    parser.add_argument("--ra", type=int, default=1)
    parser.add_argument("--replay-input", type=Path)
    args = parser.parse_args()
    common = [str(args.executable.resolve()), "--steps", str(args.steps), "--pulse",
              "--d1", str(args.d1), "--d2", str(args.d2), "--ra", str(args.ra)]
    if args.start is not None:
        common += ["--start", str(args.start)]
    if args.replay_input:
        common.extend(["--replay-input", str(args.replay_input.resolve())])
    link = ["--port", free_pair(), *network_options(args), "--loopback"]
    results = []
    checkpoints = []
    with contextlib.ExitStack() as stack:
        jobs = []
        try:
            for options in (["--verify"], link + ["1"], link + ["2"]):
                log = stack.enter_context(tempfile.TemporaryFile())
                child = subprocess.Popen(common + options, cwd=root, stdout=log, stderr=subprocess.STDOUT)
                jobs.append((child, log))
            for child, log in jobs:
                code = child.wait(timeout=180)
                log.seek(0)
                text = log.read().decode(errors="replace")
                if code or "PASS " not in text:
                    raise RuntimeError(text)
                line = text.split("PASS ")[-1].strip()
                print(line)
                results.append(dict(re.findall(r"(\w+)=([\w./]+)", line)))
                checkpoints.append([row for row in text.splitlines() if row.startswith("CHECK ")])
        finally:
            for child, _ in jobs:
                if child.poll() is None:
                    child.kill()
                child.wait()
    assert len(checkpoints[0]) == args.steps // 60
    for peer, samples in zip(results[1:], checkpoints[1:]):
        check_network(peer, args)
        assert samples == checkpoints[0], (peer["seat"], samples, checkpoints[0])
        if int(peer["confirmed"]) != args.steps or int(peer["depth"]) > 6:
            raise RuntimeError("incorrect confirmation or rollback depth")
        for field in ("inputs", "TA", "PCM", "state"):
            if peer[field] != results[0][field]:
                raise RuntimeError(f"peer {peer['seat']} differs in {field}")
    if args.lag_ms and not any(int(peer["rollbacks"]) for peer in results[1:]):
        raise RuntimeError("no rollback observed, increase --lag-ms")


if __name__ == "__main__":
    main()
