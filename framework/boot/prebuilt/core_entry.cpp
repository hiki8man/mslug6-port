#include <cstdio>
#include <exception>

#include "dream/runtime/sh4/execution_version.h"

void aw_prepare_core(bool report);

// Keep aw_core_start for offline use. Retire the math-only export so a host
// unaware of timing revisions cannot approve this core for online play.
extern "C" __declspec(dllexport) std::uint32_t __cdecl aw_core_execution_version() noexcept {
    return dream::sh4::kExecutionVersion;
}

// The core loader and the host can have different statically linked CRTs.
// Keep loader exceptions and ownership of temporary storage inside the core.
extern "C" __declspec(dllexport) int __cdecl aw_core_start(int report, char* error,
                                                           unsigned capacity) noexcept {
    try {
        aw_prepare_core(report != 0);
        return 0;
    } catch (const std::exception& e) {
        std::snprintf(error, capacity, "%s", e.what());
    } catch (...) {
        std::snprintf(error, capacity, "Unexpected core.aot startup error.");
    }
    return 1;
}
