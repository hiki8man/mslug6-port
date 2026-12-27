#include "entry.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

#include "dream/log.h"

#include "host/paths.h"

void aw_prepare_core(bool report);
#ifndef AW_EXTERNAL_AOT
const unsigned char* aw_core_digest() noexcept;
#endif
#ifdef AW_HAS_BOOT_DRIVER
int aw_offline_main(int argc, char** argv);
#endif
#ifdef AW_HAS_LAN_DRIVER
int aw_game_main(int argc, char** argv);
#endif

// Read-only and repeatable. Loading the program
// and installing its dispatch tables remain exclusive to the run entry point.
extern "C" __declspec(dllexport) int __cdecl aw_framework_info_v1(AwFrameworkInfoV1* out,
                                                                  uint32_t bytes) noexcept {
    static_assert(sizeof(AwFrameworkInfoV1) == 312);
    static_assert(sizeof(AW_FRAMEWORK_GAME_ID) <= sizeof(out->game_id));
    if (!out || bytes < sizeof(*out))
        return 1;
    *out = {};
    out->size = sizeof(*out);
    out->version = AW_FRAMEWORK_ABI;
    out->arch_bits = sizeof(void*) * 8;
    out->mode = AW_PACKAGE_MODE;
    out->program_crc32 = AW_FRAMEWORK_PROGRAM_CRC32;
#ifdef AW_HAS_BOOT_DRIVER
    out->drivers |= 1u << AW_BOOT_DRIVER;
#endif
#ifdef AW_HAS_LAN_DRIVER
    out->drivers |= 1u << AW_LAN_DRIVER;
#endif
    std::memcpy(out->game_id, AW_FRAMEWORK_GAME_ID, sizeof(AW_FRAMEWORK_GAME_ID));
#ifndef AW_EXTERNAL_AOT
    std::memcpy(out->core_sha256, aw_core_digest(), sizeof(out->core_sha256));
#endif
    return 0;
}

namespace {
struct HostScope {
    dream::host::Paths paths;

    explicit HostScope(const AwHostV2* host) {
        if (host) {
            paths = {host->root, host->data, host->settings, host->logs, host->nvram, host->states};
            dream::host::launcher = &paths;
            dream::log::attach_host(host->log_enabled, host->log_emit);
        }
    }

    ~HostScope() {
        dream::log::detach_host();
        dream::host::launcher = nullptr;
    }
};

int run(const AwHostV2* host, int driver, int argc, char** argv, char* error,
        unsigned capacity) noexcept {
    static std::atomic_flag started = ATOMIC_FLAG_INIT;
    if (!error || !capacity)
        return 1;
    error[0] = '\0';
    int (*start)(int, char**) = nullptr;
#ifdef AW_HAS_BOOT_DRIVER
    if (driver == AW_BOOT_DRIVER)
        start = aw_offline_main;
#endif
#ifdef AW_HAS_LAN_DRIVER
    if (driver == AW_LAN_DRIVER)
        start = aw_game_main;
#endif
    if (!start || argc < 1 || !argv || started.test_and_set()) {
        std::snprintf(error, capacity, "Invalid or repeated framework.dll startup request.");
        return 1;
    }
    const bool probe = host ? host->action == AW_ACTION_PROBE
                            : argc == 2 && std::strcmp(argv[1], "--aot-probe") == 0;
    const char* stage = "framework.dll";
    try {
        HostScope scope(host);
        if (host && host->action == AW_ACTION_HELP) {
            char help[] = "--help";
            char* args[] = {argv[0], help, nullptr};
            return start(2, args);
        }
        stage =
            AW_PACKAGE_MODE == AW_MODE_EXTERNAL ? "data/core.aot" : "framework.dll embedded AOT";
        try {
            aw_prepare_core(probe || std::getenv("AW_AOT_TIMING"));
        } catch (...) {
            DREAM_LOG_ERROR(Core, "Startup failed stage=core mode=%u", unsigned(AW_PACKAGE_MODE));
            throw;
        }
        stage = "framework.dll";
        return probe ? 0 : start(argc, argv);
    } catch (const std::exception& e) {
        std::snprintf(error, capacity, "%s: %s", stage, e.what());
    } catch (...) {
        std::snprintf(error, capacity, "%s: unexpected exception", stage);
    }
    return 1;
}
}  // namespace

extern "C"
    __declspec(dllexport) int __cdecl aw_framework_run_v1(int driver, int argc, char** argv,
                                                          char* error, unsigned capacity) noexcept {
    return run(nullptr, driver, argc, argv, error, capacity);
}

extern "C" __declspec(dllexport) int __cdecl aw_framework_run_v2(const AwHostV2* host, int driver,
                                                                 int argc, char** argv, char* error,
                                                                 unsigned capacity) noexcept {
    if (!host || host->size != sizeof(*host) || host->version != AW_HOST_ABI ||
        host->action > AW_ACTION_HELP || !host->root || !host->data || !host->settings ||
        !host->logs || !host->nvram || !host->states || !host->log_enabled || !host->log_emit) {
        if (error && capacity)
            std::snprintf(error, capacity, "Invalid framework.dll launcher interface.");
        return 1;
    }
    return run(host, driver, argc, argv, error, capacity);
}
