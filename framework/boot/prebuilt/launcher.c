#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "entry.h"

#if defined(_WIN64)
#define AW_ARCH "x64"
#else
#define AW_ARCH "x86"
#endif

static int fail(const char* message, int argc) {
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
           info->mode == AW_MODE_EXTERNAL ? "external" : "embedded", (unsigned)info->drivers, (unsigned)info->program_crc32);
    for (size_t i = 0; i < sizeof(info->core_sha256); ++i)
        printf("%02x", (unsigned)info->core_sha256[i]);
    putchar('\n');
}

int main(int argc, char** argv) {
    static wchar_t path[32768];
    const wchar_t name[] = L"framework.dll";
    const DWORD length = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    wchar_t* base = length && length < ARRAYSIZE(path) ? wcsrchr(path, L'\\') : NULL;
    if (!base || (size_t)(base + 1 - path) + ARRAYSIZE(name) > ARRAYSIZE(path))
        return fail("Cannot locate framework.dll beside the executable.", argc);
    memcpy(base + 1, name, sizeof(name));

    // The DLL owns process-lifetime registrations and thread-local storage.
    // Keep it loaded until process exit, including when startup fails.
    char message[512] = {0};
    HMODULE module = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) {
        DWORD code = GetLastError();
        if (code == ERROR_BAD_EXE_FORMAT)
            return fail("Invalid or wrong-architecture framework.dll or dependency. "
                        "Restore the complete " AW_ARCH " package.", argc);
        snprintf(message, sizeof(message),
                 "Cannot load framework.dll (Windows error %lu). Restore the matching " AW_ARCH
                 " package and its dependencies beside the launcher.",
                 (unsigned long)code);
        return fail(message, argc);
    }
    FARPROC query = GetProcAddress(module, AW_FRAMEWORK_INFO_ENTRY);
    FARPROC entry = GetProcAddress(module, AW_FRAMEWORK_ENTRY);
    if (!query || !entry)
        return fail("Incompatible framework.dll startup interface. Restore the matching package.", argc);
    aw_info_fn get_info;
    memcpy(&get_info, &query, sizeof(get_info));
    AwFrameworkInfoV1 info = {0};
    if (get_info(&info, sizeof(info)) || info.size != sizeof(info) ||
        info.version != AW_FRAMEWORK_ABI || !memchr(info.game_id, 0, sizeof(info.game_id)))
        return fail("Invalid framework.dll interface version or size. Restore the matching package.", argc);
    if (info.arch_bits != sizeof(void*) * 8)
        return fail("Wrong framework.dll architecture. Restore the complete " AW_ARCH " package.", argc);
    if (strcmp(info.game_id, AW_FRAMEWORK_GAME_ID) != 0) {
        snprintf(message, sizeof(message),
                 "Wrong game in framework.dll (%.120s). Restore the complete %.120s " AW_ARCH " package.",
                 info.game_id, AW_FRAMEWORK_GAME_ID);
        return fail(message, argc);
    }
    if (info.mode != AW_PACKAGE_MODE)
        return fail("Wrong framework.dll mode. Restore the matching launcher and framework.dll.", argc);
    if (!(info.drivers & (1u << AW_DRIVER)))
        return fail("The requested driver is missing from framework.dll. Restore the matching package.", argc);
    if (argc == 2 && strcmp(argv[1], "--framework-info") == 0) {
        print_info(&info);
        return 0;
    }
    aw_run_fn run;
    memcpy(&run, &entry, sizeof(run));
    int result = run(AW_DRIVER, argc, argv, message, sizeof(message));
    return message[0] ? fail(message, argc) : result;
}
