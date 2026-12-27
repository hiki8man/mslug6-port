#include <cstdio>
#include <exception>

void aw_prepare_core(bool report);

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
