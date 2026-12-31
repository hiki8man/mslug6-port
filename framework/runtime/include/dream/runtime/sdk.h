#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

// Shared by the SH-4 adapters and the ARM7 driver. The runtime deliberately
// has no dependency on a game profile, generated code, or the native library.
namespace dream::native {

void set_enabled(bool enabled) noexcept;
bool is_enabled() noexcept;

namespace sdk {

// These bit positions are part of the netplay rules fingerprint. Append only.
enum class Module : std::uint8_t {
    Ninja,
    Audio,
    Kamui,
    Fiber,
    Manager,
    SyMemory,
    Shc,
    Timer,
    System,
    Helpers,
    Manatee,
    Count
};

inline constexpr auto module_count = static_cast<std::size_t>(Module::Count);
std::string_view name(Module module) noexcept;
void set_enabled(Module module, bool value) noexcept;
// A lobby can open while a local --no-native session is still active.
// Query the configured module independently of that session's master switch.
bool configured(Module module) noexcept;
bool enabled(Module module) noexcept;
// One coherent snapshot of deviations from the framework defaults. An
// explicit +module matching its default and an omitted module are equivalent.
std::uint32_t module_overrides() noexcept;

// Process-local diagnostics only. No counters or policy enter guest snapshots.
// A miss includes a disabled hook. Unregistered sites never reach the adapter.
struct Totals {
    std::uint64_t attempts = 0;
    std::uint64_t hits = 0;
};

Totals totals(Module module) noexcept;
void set_counting(bool enabled) noexcept;

namespace detail {
extern std::atomic<bool> counting;
void count_attempt(Module module) noexcept;
void count_hit(Module module) noexcept;
}  // namespace detail

class Attempt {
public:
    explicit Attempt(Module module) noexcept
        : module_(module), active_(detail::counting.load(std::memory_order_relaxed)) {
        if (active_)
            detail::count_attempt(module_);
    }
    bool finish(bool success) const noexcept {
        if (active_ && success)
            detail::count_hit(module_);
        return success;
    }

private:
    Module module_;
    bool active_;
};

inline bool record(Module module, bool success) noexcept {
    return Attempt(module).finish(success);
}

// One active emulated machine per process. Take deltas so a restart or a
// return from a network game does not print the previous session's hits.
class Session {
public:
    Session(bool master, void (*configure_game)(bool));
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

private:
    std::array<Totals, module_count> before_{};
    bool report_;
    bool previous_;
};
}  // namespace sdk
}  // namespace dream::native
