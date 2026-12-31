"""Keep the reusable C++ layers independent of the linked title and graphics drivers."""

from pathlib import Path
import posixpath
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
# Skip comments and literals, including C++ embedded shader and generated-source strings.
TOKENS = re.compile(r'''
    //[^\n]* | /\*.*?\*/ | R"(?P<tag>[^\s()\\]{0,16})\(.*?\)(?P=tag)"
    | "(?:\\.|[^"\\\n])*" | (?<!\w)'(?:\\.|[^'\\\n])*'
    | \#\s*include\s*[<"](?P<header>[^>"\n]+)[>"]
    | (?P<driver>\b(?:dx11|dx9|gl|vk)\s*:: |
                 \b(?:render\s*::\s*|namespace\s+)(?:dx11|dx9|gl|vk)\b)
''', re.VERBOSE | re.DOTALL)
DRIVER_HEADER = re.compile(
    r'(?:^|/)(?:(?:dx11|dx9|gl|vk|vulkan|SDL3)/|d3d(?:9|11)\w*\.h$'
    r'|imgui_impl_\w+\.h$|overlay_device\.h$|frontend/presenter\.h$)', re.I)


def violations(path, source):
    boot = path.is_relative_to("framework/boot")
    render = path.is_relative_to("framework/render")
    machine = path.is_relative_to("framework/machine")
    video = path.is_relative_to("framework/video")
    state = path.is_relative_to("framework/state")
    session = path.is_relative_to("framework/session")
    network = (path.is_relative_to("framework/netplay")
               and not path.is_relative_to("framework/netplay/tests")
               and path.name not in {"launch.h", "window_input.h", "window_video.h",
                                     "window.cpp", "window_entry.cpp", "playback.cpp", "playback.h",
                                     "lobby_view.cpp", "lobby_view.h", "lobby_window.cpp", "lobby_window.h"})
    shared = machine or video or session or state
    menu = (path.is_relative_to("framework/render/ui") and path.name != "devices.cpp"
            or path == Path("framework/render/include/dream/render/ui/overlay.h"))
    neutral = (boot or menu or shared or network
               or path == Path("framework/render/include/dream/render/frontend/device.h"))
    for match in TOKENS.finditer(source):
        if match["header"]:
            header = posixpath.normpath(match["header"].replace("\\", "/"))
            if not (re.match(r"(?:\.\./)*game/", header)
                    or (render or shared or network) and re.match(
                        r"(?:\.\./)*(?:framework/)?boot/", header)
                    or shared and re.match(
                        r"(?:\.\./)*(?:framework/)?netplay/", header)
                    or (machine or state or video) and re.match(
                        r"(?:\.\./)*(?:framework/)?session/", header)
                    or network and re.match(
                        r"(?:\.\./)*(?:framework/)?netplay/(?:lobby_window|lobby_view|window|playback)\.h$", header)
                    or (machine or state) and re.match(
                        r"(?:\.\./)*(?:dream/|framework/)?(?:render|video|translator)/", header)
                    or neutral and DRIVER_HEADER.search(header)):
                continue
        elif not (neutral and match["driver"]):
            continue
        line = source.count("\n", 0, match.start()) + 1
        yield f"{path}:{line}: {match.group()}"


class TestBoundaries(unittest.TestCase):
    def test_device_boundary(self):
        launcher = Path("framework/boot/window_run.cpp")
        menu = Path("framework/render/ui/menus/video.cpp")
        driver = Path("framework/render/ui/devices.cpp")
        for path in (launcher, menu):
            self.assertTrue(list(violations(path, '#include <SDL3/SDL.h>')))
            self.assertTrue(list(violations(path, 'render::vk::Presenter presenter;')))
            self.assertFalse(list(violations(path, '#include "dream/render/frontend/device.h"')))
        self.assertFalse(list(violations(driver, '#include <vulkan/vulkan.h>')))

    def test_machine_video_boundaries(self):
        machine = Path("framework/machine/machine.cpp")
        for path in (machine, Path("framework/video/video_queue.cpp")):
            for header in ("../boot/session.h", "netplay/driver.h", "SDL3/SDL.h"):
                self.assertTrue(list(violations(path, f'#include "{header}"')))
        for header in ("video/video_queue.h", "dream/render/framebuffer.h", "dream/translator/ir.h"):
            self.assertTrue(list(violations(machine, f'#include "{header}"')))

    def test_session_and_rollback_dependencies(self):
        session = Path("framework/session/execution.cpp")
        driver = Path("framework/netplay/verify.cpp")
        core = Path("framework/netplay/machine.cpp")
        state = Path("framework/state/paged_image.h")
        for path in (session, driver, core, state):
            self.assertTrue(list(violations(path, '#include "boot/boot.h"')))
            self.assertFalse(list(violations(path, '#include "dream/runtime/checkpoint.h"')))
        self.assertTrue(list(violations(state, '#include "session/game_profile.h"')))
        self.assertTrue(list(violations(session, '#include "netplay/room.h"')))
        self.assertTrue(list(violations(driver, '#include "netplay/lobby_window.h"')))
        self.assertFalse(list(violations(core, '#include "session/execution.h"')))

    def test_cpp_dependencies(self):
        errors = []
        for layer in ("framework", "translator"):
            for path in (ROOT / layer).rglob("*"):
                if path.suffix in {".cpp", ".cc", ".cxx", ".h", ".hpp", ".inl", ".inc"}:
                    errors.extend(violations(path.relative_to(ROOT), path.read_text(encoding="utf-8")))
        self.assertFalse(errors, "Forbidden project dependencies:\n" + "\n".join(sorted(errors)))
