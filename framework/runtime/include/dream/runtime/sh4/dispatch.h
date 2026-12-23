#pragma once

#include <cstdint>
#include <functional>

namespace dream {
class Checkpoint;
class Memory;
namespace sh4 {
struct Ctx;

// Called after the nested host calls have returned or unwound and immediately
// before resuming a translated block. The next PC can differ from ctx.pc.
// A callback may replace it only together with the matching machine state.
using DispatchHook = std::function<void(std::uint32_t& next_pc)>;
void run_with_dispatch(Ctx& c, Memory& memory, std::uint32_t entry, const DispatchHook& hook);
void capture_dispatch(Checkpoint& slot);

#ifdef DREAM_NETPLAY
// A nested run_guest must never unwind the outer session's guest stack.
bool owns_dispatch_loop(const Ctx& c) noexcept;
#endif

}  // namespace sh4
}  // namespace dream
