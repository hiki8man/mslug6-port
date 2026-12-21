"""Cold start two trusted loopback peers without reading personal board files."""
import argparse
import math
import os
from pathlib import Path
import re
import runpy
import statistics
import subprocess
import tempfile
from contextlib import ExitStack

from network_sim import add_network_options, check_network, network_options


def report_replays(text, peer):
    # A depth-six correction can reuse its first step. Measure these separately.
    rows = re.findall(r"^LAN replay end_frame=\d+ rb_steps=(\d+) first_reused=(\d+) ns=(\d+)\r?$",
                      text, re.MULTILINE)
    assert len(rows) == int(peer["rollbacks"]), (len(rows), peer["rollbacks"])
    for reuse in ("0", "1"):
        times = sorted(int(ns) / 1e6 for d, r, ns in rows if d == "6" and r == reuse)
        if times:
            print(f"seat {peer['seat']} RB6 first_reused={reuse} n={len(times)} "
                  f"median={statistics.median(times):.3f}ms "
                  f"p95={times[math.ceil(.95 * len(times)) - 1]:.3f}ms "
                  f"max={times[-1]:.3f}ms over_budget={sum(t > 1000 / 60 for t in times)}")
    if not any(d == "6" for d, _, _ in rows):
        print(f"seat {peer['seat']} no six-step corrections")


def main():
    # Keep assertions about guest settings in the title's test suite.
    root = Path(__file__).resolve().parents[3]
    checks = root / "game/tests/netplay_log.py"
    game = runpy.run_path(str(checks)) if checks.is_file() else {}
    parser = argparse.ArgumentParser()
    parser.add_argument("executable", type=Path)
    parser.add_argument("--guest-executable", type=Path,
                        help="use a second independent build for seat 2")
    parser.add_argument("--require-rollback", action="store_true",
                        help="require both peers to correct at least one predicted step")
    parser.add_argument("--profile-rollback", action="store_true",
                        help="report six-step rollback cost per peer, split by first-step reuse")
    parser.add_argument("--port", type=int, default=39800)
    parser.add_argument("--host-lag-ms", type=int)
    add_network_options(parser)
    parser.add_argument("--wait-ms", type=int, default=300)
    parser.add_argument("--steps", type=int, default=1800)
    parser.add_argument("--start", type=int, help="override the game's session start VBlank")
    parser.add_argument("--d1", type=int, default=2)
    parser.add_argument("--d2", type=int, default=2)
    parser.add_argument("--ra", type=int, default=1)
    if game:
        game["add_arguments"](parser)
    parser.add_argument("--audio", action="store_true")
    parser.add_argument("--window", action="store_true")
    backends = ("dx11", "vulkan", "dx9", "dx9classic", "opengl")
    parser.add_argument("--backend", choices=backends, help="require this renderer on both peers")
    parser.add_argument("--guest-backend", choices=backends, help="override the renderer on seat 2")
    parser.add_argument("--replay-input", type=Path)
    parser.add_argument("--pulse", action="store_true")
    args = parser.parse_args()
    if (args.backend or args.guest_backend) and not args.window:
        parser.error("renderer selection requires --window")
    renderers = (args.backend, args.guest_backend or args.backend)
    common = ["--ready", "--fixed-clock", "--steps", str(args.steps),
              "--ra", str(args.ra), "--port", str(args.port),
              *network_options(args), "--d1", str(args.d1), "--d2", str(args.d2)]
    if args.start is not None:
        common += ["--start", str(args.start)]
    if args.replay_input:
        common += ["--replay-input", str(args.replay_input.resolve())]
    if args.pulse:
        common.append("--pulse")
    if args.audio:
        common.append("--audio")
    if args.window:
        common.append("--window")
    # Local paths and TOML formatting must not affect compatibility. Both peers
    # must cold boot from a blank board and leave their own files untouched.
    profile = (root / "game/game.toml").read_text(encoding="utf-8")
    profile = re.sub(r'^(path|cart|symbols) = "', r'\1 = "../../game/', profile, flags=re.M)
    profile, count = re.subn(r'^flash = ".*"$', 'flash = "aw_flash.bin"', profile, flags=re.M)
    assert count == 1
    with tempfile.TemporaryDirectory(dir=root) as temp, ExitStack() as stack:
        before, jobs, results, logs = {}, [], [], []
        host_rules = game["host_args"](args) if game else []
        try:
            for guest in (False, True):
                work = Path(temp) / ("guest" if guest else "host")
                work.mkdir()
                filename = "guest_flash.bin" if guest else "aw_flash.bin"
                local_profile = profile.replace("aw_flash.bin", filename)
                if guest:
                    local_profile = "# Seat 2\n" + local_profile.replace("../../game/", "../.././game/")
                (work / "game.toml").write_text(local_profile, encoding="utf-8")
                board = work / filename
                for sram in (False, True):
                    data = bytearray([0 if sram else 255]) * 131072
                    data[-1] = 9 if guest else 7
                    path = Path(str(board) + (".sram.bin" if sram else ""))
                    path.write_bytes(data)
                    before[path] = data, path.stat().st_mtime_ns
                log = stack.enter_context(tempfile.TemporaryFile())
                extra = (["--join", "127.0.0.1", "--volume", "45"] if guest else
                         ["--host", "127.0.0.1", "--load-wait-ms", str(args.wait_ms)])
                if not guest:
                    extra += host_rules
                if not guest and args.host_lag_ms is not None:
                    extra += ["--lag-ms", str(args.host_lag_ms)]
                exe = args.guest_executable if guest and args.guest_executable else args.executable
                cmd = [str(exe.resolve()), *common, *extra, "--config", "game.toml"]
                env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", SDL_AUDIODRIVER="dummy",
                           DREAM_LAN_HIDDEN="1")
                if args.profile_rollback:
                    env["DREAM_NETPLAY_PROFILE"] = "1"
                if renderers[guest]:
                    env["DREAM_LAN_BACKEND"] = renderers[guest]
                jobs.append((subprocess.Popen(cmd, cwd=work, stdout=log, stderr=subprocess.STDOUT, env=env), log))
            for (child, log), backend in zip(jobs, renderers):
                code = child.wait(timeout=180)
                log.seek(0)
                text = log.read().decode(errors="replace")
                logs.append(text)
                print("exit", code, flush=True)
                for line in text.splitlines():
                    if args.profile_rollback and line.startswith("LAN replay "):
                        continue
                    if line.startswith(("LAN ", "load trigger=", "barrier=",
                                        "PASS ", "netplay:", "AV ")):
                        print(line, flush=True)
                if code or "PASS " not in text:
                    print(text[-1100:])
                if code == 0:
                    assert "PASS seat=" in text
                    ready = next(line for line in text.splitlines() if line.startswith("LAN ready "))
                    assert "nvram=fresh" in ready.split(), ready
                    if args.window:
                        if backend:
                            assert f"LAN backend={backend}" in text.splitlines(), text[-1100:]
                        titles = [line for line in text.splitlines() if line.startswith("LAN title ")]
                        delay = args.d2 if "PASS seat=2 " in text else args.d1
                        ra = min(args.d1, args.d2, args.ra)
                        pattern = rf"LAN title .+ - (?:\d+RTT-\d+J|\?RTT-\?J) {delay}D (?:0|{ra})RA \d+RB"
                        assert titles and all(re.fullmatch(pattern, line) for line in titles), titles
                results.append(dict(re.findall(r"(\w+)=([\w./]+)", text)))
        finally:
            for child, _ in jobs:
                if child.poll() is None:
                    child.kill()
                child.wait()
        assert all((path.read_bytes(), path.stat().st_mtime_ns) == snapshot
                   for path, snapshot in before.items())
        for child, _ in jobs:
            assert child.returncode == 0
        a, b = results
        if game:
            game["check_peers"](logs, args)
        assert a["confirmed"] == b["confirmed"] == str(args.steps)
        for peer in (a, b):
            if "checks" in peer or not args.guest_executable:
                check_network(peer, args)
        if all("checks" in peer for peer in (a, b)) or not args.guest_executable:
            assert a["checks"] == b["checks"] == str(args.steps // 60), results
        for key in ("inputs", "TA", "PCM", "state", "nvram", "barriers", "lockstep"):
            assert a[key] == b[key], key
        if args.profile_rollback:
            for text, peer in zip(logs, results):
                report_replays(text, peer)
        if args.require_rollback:
            for peer in (a, b):
                assert int(peer["rollbacks"]) > 0 and 0 < int(peer["depth"]) <= 6, peer
        if args.audio or args.window:
            for peer in (a, b):
                assert peer["confirmed_audio"] == peer["played"] == str(args.steps)
                assert peer["underflows"] == peer["dropped"] == "0"
                if args.window:
                    # Each load boundary and the final drain can flush one
                    # corrected picture in addition to normal forward steps.
                    limit = args.steps + int(peer["barriers"]) + 1
                    assert 0 < int(peer["shown"]) <= int(peer["published"]) <= limit
                    assert int(peer["shown"]) + int(peer["replaced"]) == int(peer["published"])
                    if args.backend or args.guest_backend:
                        assert int(peer["rendered"]) > 0, peer
                    assert peer["decoded"] == "0"  # Present the selected GPU buffer directly.
            assert a["writes"] == b["writes"]
        print("PASS isolated board files, identical confirmed streams and final state")


if __name__ == "__main__":
    main()
