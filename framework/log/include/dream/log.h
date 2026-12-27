#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string_view>

namespace dream::log {
enum class Module : std::uint8_t {
    Core,
    AW,
    CPU,
    Video,
    Audio,
    Input,
    State,
    Netplay,
    Rollback,
    Game,
    Count
};
enum class Level : std::uint8_t { Inherit, Trace, Debug, Info, Warn, Error };
struct Settings {
    bool enabled = true;
    bool crash_dump = false;
    Level level = Level::Info;
    std::array<Level, static_cast<std::size_t>(Module::Count)> modules{};
};

const char* name(Module module) noexcept;
const char* name(Level level) noexcept;
Module parse_module(std::string_view text) noexcept;
Level parse_level(std::string_view text) noexcept;

// One owner around the entire restart/lobby loop. Start and stop on the main
// thread, outside worker lifetimes. Messages may originate on any worker.
class Session {
public:
    Session() = default;
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
};
bool started() noexcept;
void start(const std::filesystem::path& directory, const Settings& settings,
           const char* title) noexcept;
// The DLL borrows the launcher's logger for the entire run. Bind before
// starting any workers and detach after joining them. Callbacks must not
// throw. The formatted message is valid only during the emit call.
void attach_host(bool (*host_enabled)(unsigned, unsigned),
                 void (*emit)(unsigned, unsigned, const char*)) noexcept;
void detach_host() noexcept;
bool enabled(Module module, Level level) noexcept;
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 3, 4)))
#endif
void write(Module module, Level level, const char* format, ...) noexcept;
}  // namespace dream::log

// Keep argument evaluation (including hashes and diagnostics) off the disabled path.
// Pass trusted format strings only. Never forward arbitrary paths, peer data or errors.
#define DREAM_LOG_EVENT(category, severity, ...)                                                  \
    do {                                                                                          \
        if (::dream::log::enabled(::dream::log::Module::category, ::dream::log::Level::severity)) \
            ::dream::log::write(::dream::log::Module::category, ::dream::log::Level::severity,    \
                                __VA_ARGS__);                                                     \
    } while (false)
#define DREAM_LOG_TRACE(category, ...) DREAM_LOG_EVENT(category, Trace, __VA_ARGS__)
#define DREAM_LOG_DEBUG(category, ...) DREAM_LOG_EVENT(category, Debug, __VA_ARGS__)
#define DREAM_LOG_INFO(category, ...) DREAM_LOG_EVENT(category, Info, __VA_ARGS__)
#define DREAM_LOG_WARN(category, ...) DREAM_LOG_EVENT(category, Warn, __VA_ARGS__)
#define DREAM_LOG_ERROR(category, ...) DREAM_LOG_EVENT(category, Error, __VA_ARGS__)
