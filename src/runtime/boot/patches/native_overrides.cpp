#include "native_overrides.h"

#include <atomic>
#include <cstdint>
#include <limits>

#include "patch.h"

namespace dream::boot {
namespace {

std::atomic<bool> g_enabled{false};

class NativeOverrides final : public Patch {
public:
    NativeOverrides() : Patch("native_overrides", false) {}

    bool configure(bool enabled, const PatchOptions& options) override {
        enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave;
        set_native_overrides_enabled(enabled_);
        return enabled_;
    }

    void on_run_stopped(std::uint64_t) override { set_native_overrides_enabled(false); }

private:
    bool enabled_ = false;
};

}  // namespace

void set_native_overrides_enabled(bool enabled) noexcept {
    g_enabled.store(enabled, std::memory_order_relaxed);
}

bool native_overrides_enabled() noexcept {
    return g_enabled.load(std::memory_order_relaxed);
}

bool native_sdivsi3(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed) || c.r[0] == 0)
        return false;
    const auto lhs = static_cast<std::int32_t>(c.r[1]);
    const auto rhs = static_cast<std::int32_t>(c.r[0]);
    const std::int32_t q =
        (lhs == std::numeric_limits<std::int32_t>::min() && rhs == -1) ? lhs : (lhs / rhs);
    const auto uq = static_cast<std::uint32_t>(q);
    c.r[0] = uq;
    c.r[1] = uq;
    c.cycles += 80;
    return true;
}

bool native_udivsi3(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed) || c.r[0] == 0)
        return false;
    const std::uint32_t q = c.r[1] / c.r[0];
    c.r[0] = q;
    c.r[1] = q;
    c.cycles += 75;
    return true;
}

bool native_smodsi3(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed) || c.r[0] == 0)
        return false;
    const auto lhs = static_cast<std::int32_t>(c.r[1]);
    const auto rhs = static_cast<std::int32_t>(c.r[0]);
    const std::int32_t rem =
        (lhs == std::numeric_limits<std::int32_t>::min() && rhs == -1) ? 0 : (lhs % rhs);
    c.r[0] = static_cast<std::uint32_t>(rem);
    c.cycles += 88;
    return true;
}

bool native_umodsi3(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed) || c.r[0] == 0)
        return false;
    c.r[0] = c.r[1] % c.r[0];
    c.cycles += 82;
    return true;
}

std::unique_ptr<Patch> make_native_overrides_patch() {
    return std::make_unique<NativeOverrides>();
}

}  // namespace dream::boot
