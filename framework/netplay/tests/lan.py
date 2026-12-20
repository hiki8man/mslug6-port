"""Cold start two trusted loopback peers without reading personal board files."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile
from contextlib import ExitStack


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("executable", type=Path)
    parser.add_argument("--guest-executable", type=Path,
                        help="use a second independent build for seat 2")
    parser.add_argument("--require-rollback", action="store_true",
                        help="require both peers to correct at least one predicted step")
    parser.add_argument("--port", type=int, default=39800)
    parser.add_argument("--host-lag-ms", type=int)
    parser.add_argument("--lag-ms", type=int, default=24)
    parser.add_argument("--wait-ms", type=int, default=300)
    parser.add_argument("--steps", type=int, default=1800)
    parser.add_argument("--start", type=int, default=1600)
    parser.add_argument("--d1", type=int, default=2)
    parser.add_argument("--d2", type=int, default=2)
    parser.add_argument("--ra", type=int, default=1)
    parser.add_argument("--difficulty", type=int, choices=range(1, 9), default=5)
    parser.add_argument("--blood", type=int, choices=(0, 1), help="override the host's blood setting")
    parser.add_argument("--audio", action="store_true")
    parser.add_argument("--window", action="store_true")
    parser.add_argument("--replay-input", type=Path)
    parser.add_argument("--pulse", action="store_true")
    args = parser.parse_args()
    common = ["--ready", "--fixed-clock", "--start", str(args.start),
              "--steps", str(args.steps), "--ra", str(args.ra), "--port", str(args.port),
              "--lag-ms", str(args.lag_ms), "--d1", str(args.d1), "--d2", str(args.d2)]
    if args.replay_input:
        common += ["--replay-input", str(args.replay_input.resolve())]
    if args.pulse:
        common.append("--pulse")
    if args.audio:
        common.append("--audio")
    if args.window:
        common.append("--window")
    root = Path(__file__).resolve().parents[3]
    # Local paths and TOML formatting must not affect compatibility. Both peers
    # must cold boot from a blank board and leave their own files untouched.
    profile = (root / "game/game.toml").read_text(encoding="utf-8")
    profile = re.sub(r'^(path|cart|symbols) = "', r'\1 = "../../game/', profile, flags=re.M)
    profile, count = re.subn(r'^flash = ".*"$', 'flash = "aw_flash.bin"', profile, flags=re.M)
    assert count == 1
    with tempfile.TemporaryDirectory(dir=root) as temp, ExitStack() as stack:
        before, jobs, results, applied = {}, [], [], []
        blood = 1 if args.blood is None else args.blood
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
                         ["--host", "127.0.0.1", "--difficulty", str(args.difficulty),
                          "--load-wait-ms", str(args.wait_ms)])
                if not guest and args.host_lag_ms is not None:
                    extra += ["--lag-ms", str(args.host_lag_ms)]
                if not guest and args.blood is not None:
                    extra += ["--blood", str(args.blood)]
                exe = args.guest_executable if guest and args.guest_executable else args.executable
                cmd = [str(exe.resolve()), *common, *extra, "--config", "game.toml"]
                env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", SDL_AUDIODRIVER="dummy",
                           DREAM_LAN_HIDDEN="1")
                jobs.append((subprocess.Popen(cmd, cwd=work, stdout=log, stderr=subprocess.STDOUT, env=env), log))
            for child, log in jobs:
                code = child.wait(timeout=180)
                log.seek(0)
                text = log.read().decode(errors="replace")
                print("exit", code, flush=True)
                for line in text.splitlines():
                    if line.startswith(("LAN ", "mslug6 LAN rules:", "load trigger=", "barrier=",
                                        "PASS ", "netplay:", "AV ")):
                        print(line, flush=True)
                if code or "PASS " not in text:
                    print(text[-1100:])
                if code == 0:
                    assert "PASS seat=" in text
                    ready = next(line for line in text.splitlines() if line.startswith("LAN ready "))
                    assert f"difficulty={args.difficulty}" in ready.split(), ready
                    assert "nvram=fresh" in ready.split(), ready
                    assert f"blood={blood}" in ready.split(), ready
                    rules = [line for line in text.splitlines() if line.startswith("mslug6 LAN rules:")]
                    expected = (f"mslug6 LAN rules: region=OTHER language=ENGLISH difficulty={args.difficulty} "
                                f"blood={'on' if blood else 'off'} credits=on level=on")
                    assert all(line == expected for line in rules), rules
                    applied.append(bool(rules))
                    if args.window:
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
        # Very short cold boots may finish before the game decodes its records.
        # Both peers must reach that hook together, including during replays.
        assert applied[0] == applied[1], applied
        if args.start >= 1600:
            assert applied[0], "missing live game settings check"
        elif not applied[0]:
            print("No game settings hook observed; checked the handshake only")
        assert a["difficulty"] == b["difficulty"] == str(args.difficulty)
        assert a["confirmed"] == b["confirmed"] == str(args.steps)
        for key in ("inputs", "TA", "PCM", "state", "nvram", "barriers", "lockstep"):
            assert a[key] == b[key], key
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
                    assert peer["decoded"] == "0"  # Present the selected GPU buffer directly.
            assert a["writes"] == b["writes"]
        print("PASS isolated board files, identical confirmed streams and final state")


if __name__ == "__main__":
    main()
