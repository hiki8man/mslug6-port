#pragma once

#include <cstdint>
#include <functional>

namespace dream {
class Memory;
namespace sh4 {
struct Ctx;

// A continuation at the outer dispatcher only. The caller may restore pc and
// the machine between slices. stop_pr belongs to the original invocation.
struct DispatchSlice {
    std::function<bool()> ready;
    std::uint32_t pc = 0;
    std::uint32_t stop_pr = 0;
    bool paused = false;
};
void run_slice(Ctx& ctx, Memory& memory, std::uint32_t entry, DispatchSlice& slice);
}  // namespace sh4
}  // namespace dream
