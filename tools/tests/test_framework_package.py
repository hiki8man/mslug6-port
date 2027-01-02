"""Exercise the release packager with synthetic headers and no game data."""

from hashlib import sha256
import json
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
PWSH = shutil.which("pwsh")


def image(x86, dependency=b"kernel32.dll", *, dll=False):
    """Synthetic Win7 PE headers and one import descriptor, never executed."""
    buf = bytearray(1024)
    buf[:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, 64)
    optional = 224 if x86 else 240
    struct.pack_into("<4sHH12xHH", buf, 64, b"PE\0\0", 0x14C if x86 else 0x8664, 1,
                     optional, 0x2000 if dll else 0)
    struct.pack_into("<H", buf, 88, 0x10B if x86 else 0x20B)
    struct.pack_into("<HH", buf, 88 + 48, 6, 1)
    struct.pack_into("<I", buf, 88 + (96 if x86 else 112) + 8, 0x1000)
    struct.pack_into("<4I", buf, 88 + optional + 8, 512, 0x1000, 512, 512)
    struct.pack_into("<I8xII", buf, 512, 0x1080, 0x1040, 0x1080)
    buf[576:576 + len(dependency)] = dependency
    return bytes(buf)


@unittest.skipUnless(shutil.which("cmake"), "CMake is needed for the post-link check")
class FrameworkStampChecks(unittest.TestCase):
    def test_boot_stamp_records_the_link_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            boot = Path(tmp) / "demo_boot.exe"
            boot.write_bytes(image(False))
            digest = sha256(boot.read_bytes()).hexdigest()
            for split, external, mode in (("ON", "OFF", "framework-embedded"),
                                          ("ON", "ON", "framework-external"),
                                          ("OFF", "OFF", "static")):
                subprocess.run(["cmake", f"-DEXE={boot.as_posix()}", f"-DSPLIT={split}",
                                f"-DEXTERNAL={external}", "-P", ROOT / "cmake/BootStamp.cmake"],
                               check=True)
                self.assertEqual((boot.parent / "boot.sha256").read_text(encoding="ascii"),
                                 f"{digest}  {mode}\n")

    def test_external_framework_stamp_is_independent_of_the_core(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            dll = folder / "framework.dll"
            dll.write_bytes(image(False, dll=True))
            digest = sha256(dll.read_bytes()).hexdigest()
            subprocess.run(["cmake", f"-DDIR={folder.as_posix()}", "-DEXTERNAL=ON",
                            "-P", ROOT / "cmake/FrameworkStamp.cmake"], check=True)
            self.assertEqual((folder / "framework.sha256").read_text(encoding="ascii"),
                             f"{digest}  framework.dll\n")

    def test_embedded_relink_does_not_accept_a_replaced_core(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            manifest = folder / "aot"
            manifest.mkdir()
            (folder / "framework.dll").write_bytes(b"framework")
            core = manifest / "core.aot"
            (folder / "data").mkdir()
            (folder / "data/core.aot").write_bytes(b"ignore this old layout")
            core.write_bytes(b"first")
            digest = sha256(core.read_bytes()).hexdigest()
            (manifest / "aw_cache.sha256").write_text(digest, encoding="ascii")
            cmd = ["cmake", f"-DDIR={folder.as_posix()}", "-P", ROOT / "cmake/FrameworkStamp.cmake"]
            subprocess.run(cmd, check=True)
            stamp = folder / "framework.sha256"
            before = stamp.read_bytes()
            expected = sha256(b"framework").hexdigest().encode() + b"  framework.dll"
            self.assertEqual(before.splitlines(), [expected])
            self.assertFalse((folder / "framework-pair.sha256").exists())
            (folder / "framework.dll").write_bytes(b"relinked")
            core.write_bytes(b"other")
            failed = subprocess.run(cmd, capture_output=True)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn(b"core.aot", failed.stderr)
            self.assertEqual(before, stamp.read_bytes())


class BootProbeChecks(unittest.TestCase):
    def test_probe_needs_matching_metadata_core_and_offline_driver(self):
        check = runpy.run_path(str(ROOT / "tools/tests/check_package_boot.py"))["check"]
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp)
            for name in ("demo_boot.exe", "framework.dll", "SDL3.dll", "config.toml",
                         "data/core.aot", "data/private"):
                path = source / name
                path.parent.mkdir(exist_ok=True)
                path.write_bytes(b"fixture")

            def probe(mode, *, info=None, code=0, timing=b"AOT read=0 total=1", help_text=b"--config GAME.toml"):
                metadata = f"abi=1 size=312 game=demo arch=x86 mode={mode} drivers=3".encode()
                replies = {
                    "--framework-info": (0, info or metadata, b""),
                    "--aot-probe": (code, b"", timing),
                    "--help": (0, help_text, b""),
                }

                def launch(args, **kwargs):
                    exe, option = args
                    self.assertEqual(exe.name, "Demo.exe")
                    self.assertNotEqual(exe.parent, source)
                    self.assertNotEqual(kwargs["cwd"], source)
                    paths = {p.relative_to(exe.parent).as_posix() for p in exe.parent.rglob("*")
                             if p.is_file()}
                    expected = {"Demo.exe", "framework.dll", "SDL3.dll"}
                    if mode == "external":
                        expected.add("data/core.aot")
                    self.assertEqual(paths, expected)
                    return subprocess.CompletedProcess(args, *replies[option])

                with patch("subprocess.run", side_effect=launch) as run:
                    check(source / "demo_boot.exe", "Demo.exe", "demo", "x86", mode)
                    self.assertEqual(run.call_count, 3)

            probe("embedded")
            probe("external")
            valid = b"abi=1 size=312 game=demo arch=x86 mode=embedded drivers=3"
            for key, value in ((b"demo", b"other"), (b"x86", b"x64"),
                               (b"embedded", b"external"), (b"drivers=3", b"drivers=2")):
                with self.subTest(key=key), self.assertRaisesRegex(RuntimeError, "Expected boot driver"):
                    probe("embedded", info=valid.replace(key, value))
            with self.assertRaisesRegex(RuntimeError, "--aot-probe failed"):
                probe("embedded", code=1)
            with self.assertRaisesRegex(RuntimeError, "completed core load"):
                probe("external", timing=b"")
            with self.assertRaisesRegex(RuntimeError, "LAN driver"):
                probe("embedded", help_text=b"--config game/game.toml")


class ImportChecks(unittest.TestCase):
    def test_targets_and_standalone_runtime_dependencies(self):
        with tempfile.TemporaryDirectory() as tmp:
            files = [Path(tmp) / f for f in ("demo_boot.exe", "framework.dll", "SDL3.dll")]
            checker = [sys.executable, "-B", ROOT / "tools/check_windows_imports.py"]
            for x86, target in ((True, "win7-x86"), (False, "win7")):
                for f in files:
                    f.write_bytes(image(x86))
                subprocess.run([*checker, "--standalone", target, *files],
                               capture_output=True, check=True)
                for dependency in (b"libwinpthread-1.dll", b"libc++.dll", b"ZSTD.dll"):
                    files[1].write_bytes(image(x86, dependency))
                    p = subprocess.run([*checker, "--standalone", target, *files],
                                       capture_output=True)
                    self.assertNotEqual(p.returncode, 0)
                    self.assertIn(dependency.lower(), p.stderr)
                subprocess.run([*checker, target, *files], capture_output=True, check=True)


@unittest.skipUnless(PWSH, "requires PowerShell 7")
class ReleasePackage(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "测试 release"
        for rel in ("tools/package_release.ps1", "LICENSE", "THIRD_PARTY_NOTICES.md",
                    "notices/THIRD_PARTY_LICENSES.txt", "notices/LGPL-2.1.txt",
                    "third_party/SDL_GameControllerDB/LICENSE", "third_party/YY-Thunks-LICENSE.txt"):
            (self.root / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / rel, self.root / rel)
        self.build = self.root / "build-win"
        self.game = self.build / "game"
        profile = self.game / "profile"
        profile.mkdir(parents=True)
        (profile / "project.json").write_text(
            json.dumps(dict(id="demo", title="Demo Game", executable="Demo")), encoding="utf-8")
        self.dest = self.root / "dist/Demo"

    def configure(self, mode, compat="native", renderer="ON"):
        (self.build / "CMakeCache.txt").write_text(
            f"Python3_EXECUTABLE:FILEPATH={sys.executable}\n"
            f"DREAM_RENDERER:BOOL={renderer}\n"
            f"DREAM_WINDOWS_COMPAT:STRING={compat}\nDREAM_NETPLAY:BOOL=ON\n"
            f"AW_FRAMEWORK_DLL:BOOL={'OFF' if mode == 'static' else 'ON'}\n"
            f"AW_EXTERNAL_AOT:BOOL={'ON' if mode == 'external' else 'OFF'}\n", encoding="utf-8")

    def prepare(self, *, x86=False, mode="embedded", compat="native", release=False):
        self.bin = self.game / "Release" if release else self.game
        self.bin.mkdir(exist_ok=True)
        self.configure(mode, compat)
        for name in ("demo_boot.exe", "demo_lan.exe", "framework.dll", "SDL3.dll"):
            (self.bin / name).write_bytes(image(x86, dll=name.endswith(".dll")))
        self.boot = self.bin / "demo_boot.exe"
        # Replace only the subprocess checker in the synthetic checkout.
        # BootProbeChecks covers the real checker's launch protocol.
        self.checker = self.root / "tools/tests/check_package_boot.py"
        self.checker.parent.mkdir(exist_ok=True)
        # PowerShell may expand an 8.3 path in the CI runner's temporary directory.
        args = ["Demo.exe", "demo", "x86" if x86 else "x64", mode]
        probe = (
            "import os, sys\n"
            f"assert os.path.samefile(sys.argv[1], {str(self.boot)!r}), sys.argv\n"
            f"assert sys.argv[2:] == {args!r}, sys.argv\n"
        )
        if mode == "static":
            probe = "raise SystemExit('static package launched AOT check')\n"
        self.checker.write_text(probe, encoding="utf-8")
        self.boot_stamp = self.bin / "boot.sha256"
        tag = "static" if mode == "static" else f"framework-{mode}"
        self.boot_stamp.write_text(f"{sha256(self.boot.read_bytes()).hexdigest()}  {tag}\n",
                                   encoding="ascii")
        # Older build products and user files must never be picked up by a glob.
        (self.bin / "core.aot").write_bytes(b"stale")
        (self.bin / "unrelated.aot").write_bytes(b"other")
        (self.bin / "aot").mkdir(exist_ok=True)
        (self.bin / "aot/core.aot").write_bytes(b"build intermediate")
        (self.bin / "data").mkdir(exist_ok=True)
        self.core = self.bin / "data/core.aot"
        self.core.write_bytes(image(x86, dll=True) if mode == "external" else b"fixture")
        for name in ("data/private", "data/demo.7z", "data/game.zip", "data/chip.bin",
                     "config.toml", "logs/miss_func.tsv", "nvram/flash", "states/slot"):
            private = self.bin / name
            private.parent.mkdir(exist_ok=True)
            private.write_bytes(b"personal")
        self.stamp = self.bin / "framework.sha256"
        if mode != "static":
            self.sign(("framework.dll",))

    def sign(self, files):
        self.stamp.write_text("".join(
            f"{sha256((self.bin / f).read_bytes()).hexdigest()}  {f}\n" for f in files),
            encoding="ascii")

    def package(self, *extra, failure=None):
        p = subprocess.run([PWSH, "-NoProfile", "-NonInteractive", "-File",
                            str(self.root / "tools/package_release.ps1"), *extra],
                           cwd=self.root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           encoding="utf-8", errors="replace", timeout=60)
        if failure:
            self.assertNotEqual(p.returncode, 0, p.stdout)
            self.assertIn(failure, p.stdout)
        else:
            self.assertEqual(p.returncode, 0, p.stdout)

    def test_x86_embedded_native_and_x64_static_win7(self):
        self.prepare(x86=True)
        self.package()
        x86 = self.dest.with_name("Demo-x86")
        self.assertEqual({s.name for s in x86.iterdir()},
                         {"Demo.exe", "framework.dll", "SDL3.dll", "data", "licenses", "README.txt"})
        self.assertFalse(list((x86 / "data").iterdir()))
        self.assertFalse(list(x86.rglob("*.aot")))
        for f in ("LICENSE", "THIRD_PARTY_NOTICES.md", "notices/THIRD_PARTY_LICENSES.txt",
                  "notices/LGPL-2.1.txt", "LICENSE-SDL_GameControllerDB.txt"):
            self.assertTrue((x86 / "licenses" / f).is_file(), f)
        self.assertEqual((x86 / "framework.dll").read_bytes(), (self.bin / "framework.dll").read_bytes())
        readme = (x86 / "README.txt").read_text(encoding="utf-8")
        self.assertNotIn("core.aot", readme)
        for text in ("P2P Play", "embedded in framework.dll", "ZIP", "7Z", "licenses/LICENSE"):
            self.assertIn(text, readme)
        self.prepare(mode="static", compat="win7", release=True)
        # The Release fallback requires that there be no primary launcher.
        (self.game / "demo_boot.exe").unlink()
        self.package()
        self.assertTrue((self.dest / "Demo.exe").exists())
        self.assertTrue((self.dest / "licenses/LICENSE-YY-Thunks.txt").exists())
        self.assertFalse(list((self.dest / "data").iterdir()))
        self.assertFalse((self.dest / "core.aot").exists())
        self.assertFalse((self.dest / "framework.dll").exists())
        self.assertNotIn("framework.dll", (self.dest / "README.txt").read_text(encoding="utf-8"))

    def test_switching_modes_without_rebuilding_boot(self):
        self.prepare()
        self.configure("static")
        self.package(failure="Expected a static launcher")
        self.prepare(mode="static")
        self.configure("embedded")
        self.package(failure="Expected a framework-embedded launcher")
        self.assertFalse(self.dest.exists())

    def test_external_packages_only_the_replaceable_core_from_data(self):
        for x86 in (False, True):
            self.prepare(x86=x86, mode="external")
            dest = self.dest.with_name("Demo-x86") if x86 else self.dest
            self.package()
            self.assertEqual({s.name for s in dest.iterdir()},
                             {"Demo.exe", "framework.dll", "SDL3.dll",
                              "data", "licenses", "README.txt"})
            self.assertEqual([s.name for s in (dest / "data").iterdir()], ["core.aot"])
            self.assertEqual((dest / "data/core.aot").read_bytes(), self.core.read_bytes())
            readme = (dest / "README.txt").read_text(encoding="utf-8")
            self.assertIn("replace only data/core.aot", readme)
            self.assertNotIn("embedded in framework.dll", readme)

        # Simulate a translation-only update without updating either stamp.
        original = self.core.read_bytes()
        self.core.write_bytes(original + b"new translation")
        self.package("-OutDir", "update")
        self.assertEqual((self.root / "update/data/core.aot").read_bytes(), self.core.read_bytes())
        self.package(failure="Output directory is not empty")
        self.assertEqual((dest / "data/core.aot").read_bytes(), original)

    def test_external_requires_a_module_for_the_target_architecture(self):
        self.prepare(mode="external")
        self.core.unlink()
        self.package(failure="Missing")
        self.core.write_bytes(image(False))
        self.package(failure="Expected a DLL")
        self.core.write_bytes(image(True, dll=True))
        self.package(failure="core.aot does not match")
        self.assertFalse(self.dest.exists())

    def test_external_launcher_is_required_exactly_in_external_mode(self):
        self.prepare(mode="external")
        self.configure("embedded")
        self.package(failure="Expected a framework-embedded launcher")
        self.prepare(mode="embedded")
        self.configure("external")
        self.package(failure="Expected a framework-external launcher")
        cache = self.build / "CMakeCache.txt"
        cache.write_text(cache.read_text(encoding="utf-8").replace(
            "AW_FRAMEWORK_DLL:BOOL=ON", "AW_FRAMEWORK_DLL:BOOL=OFF"), encoding="utf-8")
        self.package(failure="AW_EXTERNAL_AOT requires")
        self.assertFalse(self.dest.exists())

    def test_old_framework_build_cannot_be_repackaged(self):
        self.prepare()
        # The previous DLL modes shared a launcher tag. Even a newer DLL
        # beside a stale launcher must require a fresh boot build.
        old = f"{sha256(self.boot.read_bytes()).hexdigest()}  framework\n"
        self.boot_stamp.write_text(old, encoding="ascii")
        self.package(failure="Expected a framework-embedded launcher")
        self.prepare()
        self.stamp.rename(self.bin / "framework-pair.sha256")
        self.package(failure="Missing framework.sha256")
        self.assertFalse(self.dest.exists())

    def test_boot_hash_and_legacy_static_build(self):
        for mode in ("embedded", "static"):
            self.prepare(mode=mode)
            self.boot.write_bytes(image(False) + b"changed")
            self.package(failure="fingerprint mismatch")
            self.boot_stamp.unlink()
            if mode == "embedded":
                self.package(failure="Missing boot.sha256")
            self.assertFalse(self.dest.exists())
        self.package()
        self.assertEqual((self.dest / "Demo.exe").read_bytes(), self.boot.read_bytes())

    def test_headless_with_leftover_window_binaries(self):
        self.prepare()
        self.configure("embedded", renderer="OFF")
        self.package(failure="Cannot package a headless build")
        self.assertFalse(self.dest.exists())

    def test_embedded_dll_needs_no_external_core_and_protects_existing_package(self):
        self.prepare()
        for name in ("core.aot", "aot/core.aot", "data/core.aot"):
            (self.bin / name).unlink()
        self.package("-OutDir", "my package")
        dest = self.root / "my package"
        self.assertTrue((dest / "framework.dll").exists())
        self.assertFalse((dest / "core.aot").exists())
        self.assertFalse(list((dest / "data").iterdir()))
        save = dest / "data/save"
        save.write_bytes(b"keep")
        self.package("-OutDir", "my package", failure="Output directory is not empty")
        self.assertEqual(save.read_bytes(), b"keep")

    def test_mismatch_and_missing_dll_fail_before_copy(self):
        self.prepare()
        (self.bin / "framework.dll").write_bytes(b"changed")
        self.package(failure="fingerprint mismatch")
        (self.bin / "framework.dll").unlink()
        self.package(failure="framework.dll")
        self.assertFalse(self.dest.exists())

    def test_failed_live_probe_does_not_create_output(self):
        self.prepare()
        self.checker.write_text("raise SystemExit(1)\n", encoding="utf-8")
        self.package(failure="Cannot verify demo_boot")
        self.assertFalse(self.dest.exists())

    def test_mismatched_architecture(self):
        self.prepare()
        (self.bin / "framework.dll").write_bytes(image(True, dll=True))
        self.sign(("framework.dll",))
        self.package(failure="framework.dll does not match")
        (self.bin / "SDL3.dll").write_bytes(image(True))
        self.package(failure="SDL3.dll does not match")
        self.assertFalse(self.dest.exists())

    def test_manifest_must_match_expected_filenames(self):
        self.prepare()
        self.sign(("framework.dll", "data/core.aot"))
        self.package(failure="Expected a single SHA-256 entry")
        self.sign(("unrelated.aot",))
        self.package(failure="Expected a single SHA-256 entry")
        self.assertFalse(self.dest.exists())


if __name__ == "__main__":
    unittest.main()
