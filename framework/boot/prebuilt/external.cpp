// The game and its runtime stay in framework.dll. The replaceable module
// owns its translated code, registration data and native linker tables.
#include <cstring>
#include <stdexcept>
#include <string>

#include "host/paths.h"
#include <windows.h>

#ifdef DREAM_NETPLAY
#include "dream/runtime/mem/write_watch.h"

#include "netplay/compatibility.h"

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
    HMODULE data = LoadLibraryExW(
        path, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE);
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
    std::filesystem::path core;
    if (dream::host::launcher) {
        core = dream::host::launcher->data / "core.aot";
    } else {
        wchar_t path[32768];
        const auto n = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
        if (!n || n >= ARRAYSIZE(path))
            throw std::runtime_error("Cannot locate data/core.aot.");
        core = std::filesystem::path(path).parent_path() / "data" / "core.aot";
    }
    const auto* path = core.c_str();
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
    using Start = int(__cdecl*)(int, char*, unsigned);
    Start start;
    static_assert(sizeof(start) == sizeof(init));
    std::memcpy(&start, &init, sizeof(start));
    char error[384]{};
    if (start(report, error, sizeof(error)))
        throw std::runtime_error(error);
#ifdef DREAM_NETPLAY
    // An unversioned core is still valid for offline play.
    const auto query = GetProcAddress(module, "aw_core_execution_version");
    using Version = std::uint32_t(__cdecl*)() noexcept;
    Version version;
    static_assert(sizeof(version) == sizeof(query));
    std::memcpy(&version, &query, sizeof(version));
    dream::netplay::set_external_core_version(version ? version() : 0);
#endif
}
