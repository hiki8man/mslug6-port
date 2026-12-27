#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Fixed startup ABI. Both argv and the diagnostic buffer belong to the caller.
// A new incompatible signature requires a different exported name.
#define AW_BOOT_DRIVER 0
#define AW_LAN_DRIVER 1
#define AW_FRAMEWORK_INFO_ENTRY "aw_framework_info_v1"
#define AW_FRAMEWORK_ENTRY "aw_framework_run_v1"
#define AW_FRAMEWORK_ABI 1u
// Modes 1 and 2 were legacy DLLs. Reject them before running either driver.
#define AW_MODE_EMBEDDED 3u
#define AW_MODE_EXTERNAL 4u
#ifdef AW_EXTERNAL_AOT
#define AW_PACKAGE_MODE AW_MODE_EXTERNAL
#else
#define AW_PACKAGE_MODE AW_MODE_EMBEDDED
#endif

// The caller owns the entire result. There are no module-relative pointers.
typedef struct {
    uint32_t size;
    uint32_t version;
    uint32_t arch_bits;
    uint32_t mode;
    uint32_t program_crc32;
    uint32_t drivers;  // one bit per AW_*_DRIVER
    char game_id[256];
    uint8_t core_sha256[32];  // Embedded resource hash, zero when the core is replaceable
} AwFrameworkInfoV1;

typedef int(__cdecl* aw_info_fn)(AwFrameworkInfoV1* out, uint32_t bytes);
typedef int(__cdecl* aw_run_fn)(int driver, int argc, char** argv, char* error, unsigned capacity);

// Metadata stays at v1. The v2 run call borrows immutable UTF-16 paths and
// callbacks for its duration. Each module owns its own CRT and C++ objects.
#define AW_HOST_ENTRY "aw_framework_run_v2"
#define AW_HOST_ABI 2u
#define AW_ACTION_PLAY 0u
#define AW_ACTION_PROBE 1u
#define AW_ACTION_HELP 2u

typedef struct {
    uint32_t size, version, action;
    const wchar_t *root, *data, *settings, *logs, *nvram, *states;
    bool(__cdecl* log_enabled)(unsigned module, unsigned level);
    void(__cdecl* log_emit)(unsigned module, unsigned level, const char* message);
} AwHostV2;

typedef int(__cdecl* aw_host_run_fn)(const AwHostV2*, int driver, int argc, char** argv,
                                     char* error, unsigned capacity);
