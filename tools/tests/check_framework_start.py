"""Exercise the real packaged launcher without a cartridge or a game window."""

import argparse
import ctypes
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
from typing import Optional, Tuple


def resource_data(dll: Path, number: int) -> Tuple[int, bytes]:
    # A data-only mapping can read either PE architecture without executing
    # the DLL or resolving any of its imports in the Python process.
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    ptr = ctypes.c_void_p
    dword = ctypes.c_uint32

    def api(name, result, *args):
        fn = getattr(kernel, name)
        fn.restype = result
        fn.argtypes = args

        def checked(*values):
            value = fn(*values)
            if not value:
                raise ctypes.WinError(ctypes.get_last_error())
            return value

        return checked

    load = api("LoadLibraryExW", ptr, ctypes.c_wchar_p, ptr, dword)
    find = api("FindResourceW", ptr, ptr, ptr, ptr)
    size = api("SizeofResource", dword, ptr, ptr)
    resource = api("LoadResource", ptr, ptr, ptr)
    lock = api("LockResource", ptr, ptr)
    free = api("FreeLibrary", ctypes.c_int, ptr)
    module = load(str(dll), None, 0x02)  # LOAD_LIBRARY_AS_DATAFILE
    try:
        info = find(module, number, 10)  # RT_RCDATA
        data = lock(resource(module, info))
        # A data-file mapping has the raw file layout. The low handle bit
        # distinguishes it from an executable module. Check before editing.
        if not (module & 1):
            raise RuntimeError(f"{dll} was not mapped as a data file")
        return data - (module & ~1), ctypes.string_at(data, size(module, info))
    finally:
        free(module)


def damage_resource(path: Path, number: int) -> None:
    offset, data = resource_data(path, number)
    with path.open("r+b") as stream:
        stream.seek(offset)
        if stream.read(len(data)) != data:
            raise RuntimeError(f"incorrect resource offset for {path}")
        index = len(data) // 2
        stream.seek(offset + index)
        # For the identity test keep the modified game ID syntactically valid.
        byte = data[index] ^ 1
        if number == 102:
            byte = ord("a") if data[index] != ord("a") else ord("b")
        stream.write(bytes([byte]))


def check(exe: Path, other: Optional[Path] = None, *, other_game: Optional[Path] = None,
          replacement: Optional[Path] = None) -> None:
    exe = exe.absolute()
    with tempfile.TemporaryDirectory(prefix="aw-framework-") as temp:
        cwd = Path(temp)
        app = cwd / "测试 启动"
        app.mkdir()
        for name in (exe.name, "framework.dll", "SDL3.dll"):
            src = exe.parent / name
            if src.exists():
                shutil.copyfile(src, app / name)
        dll = app / "framework.dll"
        env = dict(os.environ, TEMP=str(cwd), TMP=str(cwd))

        def snapshot():
            return {p: (p.stat().st_size, p.stat().st_mtime_ns) for p in cwd.rglob("*")}

        def launch(*args: str):
            return subprocess.run([app / exe.name, *args], cwd=cwd, env=env,
                                  capture_output=True, timeout=30)

        def read_only(option: str, *expected_output: bytes, failure: bool = False) -> None:
            files = snapshot()
            r = launch(option)
            output = r.stderr if failure else r.stdout
            if (r.returncode != int(failure) or snapshot() != files
                    or any(token not in output for token in expected_output)):
                raise RuntimeError(f"{option}: exit {r.returncode}, {r.stdout!r} {r.stderr!r}")
            print(f"PASS read-only {option}")

        def startup_error(stage: str, *, logging: bool = True, profile: str = "") -> None:
            # Explicit arguments avoid the GUI error dialog.
            files = snapshot()
            r = launch("--config", profile)
            after = snapshot()
            if r.returncode != 1:
                raise RuntimeError(f"{stage}: exit {r.returncode}, {r.stderr!r}")
            if not logging:
                if after != files:
                    raise RuntimeError(f"{stage}: disabled startup logging wrote to disk")
                return
            logs = app / "logs"
            new_files = set(after) - set(files) - {logs}
            if len(new_files) != 1:
                raise RuntimeError(f"{stage}: expected one process log, found {new_files}")
            path, = new_files
            if path.parent != logs or path.suffix != ".log":
                raise RuntimeError(f"{stage}: unexpected startup file {path}")
            text = path.read_bytes()
            if (text.count(b"Session ended") != 1
                    or f"stage={stage}".encode("ascii") not in text
                    or (stage == "framework-load" and b"code=" not in text)
                    or b"--config" in text or cwd.name.encode("utf-8") in text
                    or app.name.encode("utf-8") in text):
                raise RuntimeError(f"{stage}: missing or unsafe startup diagnostic")
            print(f"PASS private startup log for {stage}")

        def damaged_startup() -> None:
            read_only("--help", b"--config")
            startup_error("core")

        # Ask the launcher so a 64-bit test process can also query 32-bit builds.
        before = snapshot()
        result = launch("--framework-info")
        result.check_returncode()
        fields = dict(pair.split("=", 1) for pair in result.stdout.decode("ascii").split())
        image = (app / exe.name).read_bytes()
        pe = struct.unpack_from("<I", image, 0x3c)[0]
        machine = struct.unpack_from("<H", image, pe + 4)[0]
        external = fields.get("mode") == "external"
        digest = "0" * 64 if external else hashlib.sha256(resource_data(dll, 101)[1]).hexdigest()
        expected = dict(abi="1", size="312", arch={0x14c: "x86", 0x8664: "x64"}[machine],
                        mode="external" if external else "embedded", core_sha256=digest)
        if (not expected.items() <= fields.items() or snapshot() != before
                or not re.fullmatch(r"[a-z][a-z0-9_]*", fields.get("game", ""))
                or not re.fullmatch(r"[0-9a-f]{8}", fields.get("program_crc32", ""))
                or fields.get("drivers") not in ("1", "2", "3")):
            raise RuntimeError(f"invalid read-only framework info: {fields}")
        print("PASS read-only identity", fields["game"], fields["arch"], fields["mode"])

        def probe(label: str, error: bytes = b"") -> None:
            files = snapshot()
            r = launch("--aot-probe")
            if (r.returncode != (1 if error else 0)
                    or (error or b"AOT read=") not in r.stderr or snapshot() != files):
                raise RuntimeError(f"{label}: exit {r.returncode}, {r.stderr!r}")
            print(f"PASS {label}")

        core = app / "data/core.aot"
        if external:
            source = exe.parent / "data/core.aot"
            # A good core in the working directory must not hide a missing
            # or broken core beside the launcher.
            (cwd / "data").mkdir()
            shutil.copyfile(source, cwd / "data/core.aot")
            probe("missing external core", b"core.aot")
            core.parent.mkdir()
            core.write_bytes(b"broken")
            probe("invalid external core", b"core.aot")
            shutil.copyfile(source, core)
            if resource_data(core, 102)[1] != fields["game"].encode("utf-8"):
                raise RuntimeError("unexpected game ID in core.aot")
            probe("Unicode path with external core")
            damage_resource(core, 102)
            probe("wrong game ID in external core", b"Wrong game")
            shutil.copyfile(source, core)
            damage_resource(core, 101)
            probe("damaged external payload", b"damaged embedded core")
            damaged_startup()
            if other and (other / "data/core.aot").is_file():
                shutil.copyfile(other / "data/core.aot", core)
                probe("opposite architecture core", b"core.aot")
            shutil.copyfile(source, core)
            if replacement:
                def host_hashes():
                    return [hashlib.sha256(p.read_bytes()).digest() for p in (app / exe.name, dll)]

                original = host_hashes()
                if resource_data(replacement, 101)[1] == resource_data(core, 101)[1]:
                    raise RuntimeError("replacement has the same compressed program")
                shutil.copyfile(replacement, core)
                probe("replacement core")
                shutil.copyfile(source, core)
                probe("original core after replacement")
                if host_hashes() != original:
                    raise RuntimeError("launcher or framework.dll changed during core replacement")
                print("PASS unchanged launcher and framework.dll hashes")
        else:
            if replacement:
                raise RuntimeError("--replacement requires an external AOT package")
            probe("Unicode path without external program files")
            core.parent.mkdir()
            core.write_bytes(b"stale")
            probe("ignore stale external core")
            # A valid external copy must never mask a corrupted DLL resource.
            core.write_bytes(resource_data(dll, 101)[1])
            damage_resource(dll, 101)
            probe("damaged embedded core", b"damaged")
            damaged_startup()

        shutil.copyfile(exe.parent / dll.name, cwd / dll.name)
        dll.unlink()
        probe("missing DLL", b"framework.dll")
        read_only("--framework-info", b"framework.dll", failure=True)
        read_only("--version", fields["game"].encode("ascii"), fields["arch"].encode("ascii"))
        startup_error("framework-load")
        config = app / "config.toml"
        config.write_text("[logging]\nenabled = false\n", encoding="utf-8")
        startup_error("framework-load", logging=False)
        legacy = app / "data/config.toml"
        config.rename(legacy)
        startup_error("framework-load", logging=False)
        legacy.unlink()
        dev = cwd / "developer"
        dev.mkdir()
        (dev / "game.toml").write_text("[atomiswave]\ncart = 'chips'\n", encoding="utf-8")
        (dev / "config.toml").write_text("[logging]\nenabled = false\n", encoding="utf-8")
        startup_error("framework-load", logging=False, profile="developer/game.toml")
        (dev / "game.toml").write_text("[game]\nid = 'sample'\n", encoding="utf-8")
        (dev / "cartridge.toml").write_text("[boot]\ntitle = 'Sample'\nentry = 0\n", encoding="utf-8")
        (cwd / "local").mkdir()
        (dev / "config.toml").rename(cwd / "local/config.toml")
        startup_error("framework-load", logging=False, profile="developer/game.toml")
        print("PASS root, legacy, developer and minimal profile logging preferences")
        if other:
            shutil.copyfile(other / dll.name, dll)
            probe("opposite architecture DLL", b"framework.dll")
        if other_game:
            shutil.copyfile(other_game / dll.name, dll)
            probe(f"mismatched package {other_game}", b"Wrong game")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--other-architecture", type=Path)
    parser.add_argument("--other-game", type=Path, help="same-architecture package of a different game")
    parser.add_argument("--replacement", type=Path,
                        help="different, trusted core.aot for the same game and architecture")
    args = parser.parse_args()
    check(args.exe, args.other_architecture, other_game=args.other_game, replacement=args.replacement)
