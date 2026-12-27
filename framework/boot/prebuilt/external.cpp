// The game and its runtime stay in framework.dll. The replaceable module
// owns its translated code, registration data and native linker tables.
#include <windows.h>

#include <cstring>
#include <cwchar>
#include <stdexcept>
#include <string>

#ifdef DREAM_NETPLAY
#include "dream/runtime/mem/write_watch.h"

namespace dream::mem {
extern "C" __declspec(dllexport) WriteWatch* aw_active_write_watch() noexcept {
    return WriteWatch::active;
}
}  // namespace dream::mem
#endif

namespace {
void check_game(const wchar_t* path) {
    // Read the ID before running any code from this module. This is an
    // identity check only. An external core must come from a trusted source.
    HMODULE data = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE |
                                                   LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE);
    if (!data)
        throw std::runtime_error("Cannot read data/core.aot (Windows error " +
                                 std::to_string(GetLastError()) + ").");
    const auto info = FindResourceW(data, MAKEINTRESOURCEW(102), MAKEINTRESOURCEW(10));
    const auto handle = info ? LoadResource(data, info) : nullptr;
    const auto id = handle ? LockResource(handle) : nullptr;
    constexpr char game[] = AW_FRAMEWORK_GAME_ID;
    const bool match = id && SizeofResource(data, info) == sizeof(game) - 1 &&
                       std::memcmp(id, game, sizeof(game) - 1) == 0;
    FreeLibrary(data);
    if (!match)
        throw std::runtime_error("Wrong game or missing game ID in data/core.aot.");
}
}  // namespace

void aw_prepare_core(bool report) {
    wchar_t path[32768];
    constexpr wchar_t name[] = L"data\\core.aot";
    const auto n = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    auto* base = n && n < ARRAYSIZE(path) ? std::wcsrchr(path, L'\\') : nullptr;
    if (!base || static_cast<size_t>(base + 1 - path) + ARRAYSIZE(name) > ARRAYSIZE(path))
        throw std::runtime_error("Cannot locate data/core.aot.");
    std::memcpy(base + 1, name, sizeof(name));
    check_game(path);

    // Keep this module loaded through process exit. The SH-4 dispatch and
    // resume tables retain pointers into it, including after a game restart.
    const auto module = LoadLibraryExW(path, nullptr, 0);
    if (!module)
        throw std::runtime_error("Cannot load data/core.aot (Windows error " +
                                 std::to_string(GetLastError()) + ").");
    const auto init = GetProcAddress(module, "aw_core_start");
    if (!init)
        throw std::runtime_error("Missing entry point in data/core.aot.");
    using Start = int (__cdecl *)(int, char*, unsigned);
    Start start;
    static_assert(sizeof(start) == sizeof(init));
    std::memcpy(&start, &init, sizeof(start));
    char error[384]{};
    if (start(report, error, sizeof(error)))
        throw std::runtime_error(error);
}
