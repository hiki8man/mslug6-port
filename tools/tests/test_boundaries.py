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
    menu = (path.is_relative_to("framework/render/ui") and path.name != "devices.cpp"
            or path == Path("framework/render/include/dream/render/ui/overlay.h"))
    neutral = boot or menu or path == Path("framework/render/include/dream/render/frontend/device.h")
    for match in TOKENS.finditer(source):
        if match["header"]:
            header = posixpath.normpath(match["header"].replace("\\", "/"))
            if not (re.match(r"(?:\.\./)*game/", header)
                    or render and re.match(r"(?:\.\./)*(?:framework/)?boot/", header)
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

    def test_cpp_dependencies(self):
        errors = []
        for layer in ("framework", "translator"):
            for path in (ROOT / layer).rglob("*"):
                if path.suffix in {".cpp", ".cc", ".cxx", ".h", ".hpp", ".inl", ".inc"}:
                    errors.extend(violations(path.relative_to(ROOT), path.read_text(encoding="utf-8")))
        self.assertFalse(errors, "Forbidden project dependencies:\n" + "\n".join(sorted(errors)))
