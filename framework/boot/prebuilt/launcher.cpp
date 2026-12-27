#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <bit>

#include "entry.h"
#include "host/startup.h"
#include <stdio.h>
#include <string.h>
#include <windows.h>

#if defined(_WIN64)
#define AW_ARCH "x64"
#else
#define AW_ARCH "x86"
#endif

namespace {
using namespace dream::host;

int fail(const char* message, int argc, const char* stage = "framework-interface",
         unsigned code = 0) {
    DREAM_LOG_ERROR(Core, "Startup failed stage=%s code=%u", stage, code);
    fprintf(stderr, "%s\n", message);
#ifdef AW_WINDOW_LAUNCHER
    if (argc == 1)
        MessageBoxA(NULL, message, "Startup error", MB_OK | MB_ICONERROR);
#else
    (void)argc;
#endif
    return 1;
}

static void print_info(const AwFrameworkInfoV1* info) {
    printf("abi=%u size=%u game=%s arch=%s mode=%s drivers=%u program_crc32=%08x core_sha256=",
           (unsigned)info->version, (unsigned)info->size, info->game_id, AW_ARCH,
           info->mode == AW_MODE_EXTERNAL ? "external" : "embedded", (unsigned)info->drivers,
           (unsigned)info->program_crc32);
    for (size_t i = 0; i < sizeof(info->core_sha256); ++i)
        printf("%02x", (unsigned)info->core_sha256[i]);
    putchar('\n');
}

int launch(int argc, char** argv) {
    const auto action = command(argc, argv);
    if (action == Command::Version) {
        printf("%s %s %s\n", AW_FRAMEWORK_GAME_ID, AW_VERSION, AW_ARCH);
        return 0;
    }
    wchar_t file[32768];
    const DWORD length = GetModuleFileNameW(nullptr, file, ARRAYSIZE(file));
    if (!length || length >= ARRAYSIZE(file))
        return fail("Cannot locate the application directory.", argc, "application-path");
    const auto paths = Paths::portable(std::filesystem::path(file).parent_path());
    if (action == Command::Play) {
#ifdef AW_INTEGRATED_LOBBY
        constexpr bool integrated = true;
#else
        constexpr bool integrated = false;
#endif
        start_logging(paths, AW_FRAMEWORK_GAME_ID, argc, argv, AW_DRIVER == AW_LAN_DRIVER,
                      integrated);
        DREAM_LOG_INFO(Core, "Launcher version=%s driver=%u mode=%u", AW_VERSION,
                       unsigned(AW_DRIVER), unsigned(AW_PACKAGE_MODE));
    }
    const auto path = paths.root / "framework.dll";
    // The DLL owns process-lifetime registrations and thread-local storage.
    // Keep it loaded until process exit, including when startup fails.
    char message[512]{};
    HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) {
        DWORD code = GetLastError();
        if (code == ERROR_BAD_EXE_FORMAT)
            return fail(
                "Invalid or wrong-architecture framework.dll or dependency. "
                "Restore the complete " AW_ARCH " package.",
                argc, "framework-load", code);
        snprintf(message, sizeof(message),
                 "Cannot load framework.dll (Windows error %lu). Restore the matching " AW_ARCH
                 " package and its dependencies beside the launcher.",
                 (unsigned long)code);
        return fail(message, argc, "framework-load", code);
    }
    const auto get_info =
        std::bit_cast<aw_info_fn>(GetProcAddress(module, AW_FRAMEWORK_INFO_ENTRY));
    AwFrameworkInfoV1 info{};
    if (!get_info || get_info(&info, sizeof(info)) || info.size != sizeof(info) ||
        info.version != AW_FRAMEWORK_ABI || !memchr(info.game_id, 0, sizeof(info.game_id)))
        return fail(
            "Invalid framework.dll interface version or size. Restore the matching package.", argc);
    if (info.arch_bits != sizeof(void*) * 8)
        return fail("Wrong framework.dll architecture. Restore the complete " AW_ARCH " package.",
                    argc);
    if (strcmp(info.game_id, AW_FRAMEWORK_GAME_ID) != 0) {
        snprintf(message, sizeof(message),
                 "Wrong game in framework.dll (%.120s). Restore the complete %.120s " AW_ARCH
                 " package.",
                 info.game_id, AW_FRAMEWORK_GAME_ID);
        return fail(message, argc);
    }
    if (info.mode != AW_PACKAGE_MODE)
        return fail("Wrong framework.dll mode. Restore the matching launcher and framework.dll.",
                    argc);
    if (!(info.drivers & (1u << AW_DRIVER)))
        return fail(
            "The requested driver is missing from framework.dll. Restore the matching package.",
            argc);
    if (action == Command::Info) {
        print_info(&info);
        return 0;
    }
    const auto run = std::bit_cast<aw_host_run_fn>(GetProcAddress(module, AW_HOST_ENTRY));
    if (!run)
        return fail("Incompatible framework.dll startup interface. Restore the matching package.",
                    argc);
    const AwHostV2 host{sizeof(AwHostV2),
                        AW_HOST_ABI,
                        action == Command::Probe  ? AW_ACTION_PROBE
                        : action == Command::Help ? AW_ACTION_HELP
                                                  : AW_ACTION_PLAY,
                        paths.root.c_str(),
                        paths.data.c_str(),
                        paths.settings.c_str(),
                        paths.logs.c_str(),
                        paths.nvram.c_str(),
                        paths.states.c_str(),
                        log_enabled,
                        log_emit};
    const int result = run(&host, AW_DRIVER, argc, argv, message, sizeof(message));
    if (message[0])
        return fail(message, argc, "framework-run", unsigned(result));
    if (result)
        DREAM_LOG_ERROR(Core, "Driver exited code=%d", result);
    return result;
}
}  // namespace

int main(int argc, char** argv) {
    dream::log::Session logging;
    try {
        return launch(argc, argv);
    } catch (...) {
        return fail("Unexpected launcher error.", argc, "launcher");
    }
}
