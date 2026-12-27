#pragma once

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

typedef int (__cdecl *aw_info_fn)(AwFrameworkInfoV1* out, uint32_t bytes);
typedef int (__cdecl *aw_run_fn)(int driver, int argc, char** argv, char* error, unsigned capacity);
