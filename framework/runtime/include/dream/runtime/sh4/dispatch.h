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
// A pending VBlank normally reaches the dispatcher through a guest context switch.
// If it runs late, the adapter may also authorize a known resumable loop back-edge.
// The request expires at the next dispatch, including a natural one.
using DispatchGuard = bool (*)(std::uint32_t pc, std::uint32_t pr) noexcept;
void request_dispatch(Ctx& c, std::uint64_t earliest, DispatchGuard guard) noexcept;
#endif

}  // namespace sh4
}  // namespace dream
