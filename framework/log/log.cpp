#include "dream/log.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <thread>

#include "file_sink.h"

namespace dream::log {
namespace {
using namespace std::chrono;
constexpr std::array modules = {"core",  "aw",    "cpu",     "video",    "audio",
                                "input", "state", "netplay", "rollback", "game"};
constexpr std::array levels = {"inherit", "trace", "debug", "info", "warn", "error"};
constexpr std::array labels = {"", "TRACE", "DEBUG", "INFO ", "WARN ", "ERROR"};
static_assert(modules.size() == static_cast<std::size_t>(Module::Count));
static_assert(levels.size() == static_cast<std::size_t>(Level::Error) + 1);

struct Record {
    system_clock::time_point time;
    Level level;
    Module module;
    char message[512];
};

struct Batch {
    std::array<Record, 256> records;
    std::size_t used = 0;
    unsigned dropped = 0;
    bool urgent = false;
};

struct Writer {
    detail::FileSink sink;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    Batch buffers[2];
    Batch* pending = &buffers[0];
    std::thread worker;

    // Only the consumer touches the last warning for each module.
    std::array<Record, modules.size()> warnings{};
    unsigned suppressed = 0;

    bool emit(const Record& item) noexcept {
        if (item.level == Level::Warn) {
            auto& previous = warnings[static_cast<std::size_t>(item.module)];
            if (item.time >= previous.time && item.time - previous.time < seconds(1) &&
                std::strcmp(item.message, previous.message) == 0) {
                ++suppressed;
                return true;
            }
            previous = item;
        }
        const auto stamp = system_clock::to_time_t(item.time);
        const auto ms = duration_cast<milliseconds>(item.time.time_since_epoch()).count() % 1000;
        std::tm local{};
#ifdef _WIN32
        localtime_s(&local, &stamp);
#else
        localtime_r(&stamp, &local);
#endif
        char line[632];
        std::snprintf(line, sizeof line, "[%02d:%02d:%02d.%03d] [%s] [%s] %s\n", local.tm_hour,
                      local.tm_min, local.tm_sec, static_cast<int>(ms),
                      labels[static_cast<std::size_t>(item.level)], name(item.module),
                      item.message);
        return sink.append(line);
    }

    void drain() {
        Batch* ready = &buffers[1];
        for (;;) {
            bool final;
            {
                std::unique_lock guard(mutex);
                wake.wait(guard, [&] { return stopping || pending->used != 0; });
                wake.wait_for(guard, milliseconds(250),
                              [&] { return stopping || pending->urgent || pending->used >= 64; });
                std::swap(ready, pending);
                final = stopping;
            }
            // No disk operations or time conversions under the producer lock.
            for (std::size_t i = 0; i < ready->used; ++i)
                if (!emit(ready->records[i]))
                    return;
            if (ready->dropped || (final && suppressed)) {
                char line[128];
                std::snprintf(line, sizeof line,
                              "[WARN ] [core] queue_dropped=%u repeated_warnings=%u\n",
                              ready->dropped, suppressed);
                if (!sink.append(line))
                    return;
                suppressed = 0;
            }
            ready->used = 0;
            ready->dropped = 0;
            ready->urgent = false;
            if (final)
                return;
        }
    }

    ~Writer() {
        if (worker.joinable()) {
            {
                std::lock_guard guard(mutex);
                stopping = true;
            }
            wake.notify_one();
            worker.join();
            detail::uninstall_crash_handler();
        }
    }
};

// The owner outlives all logging call sites, including audio and rendering teardown.
std::unique_ptr<Writer> writer;
void (*host_emit)(unsigned, unsigned, const char*) = nullptr;
bool attempted = false;
std::array<std::atomic<Level>, modules.size()> thresholds{};

void disable() noexcept {
    for (auto& threshold : thresholds) threshold.store(Level::Inherit, std::memory_order_relaxed);
}
}  // namespace

const char* name(Module module) noexcept {
    return module < Module::Count ? modules[static_cast<std::size_t>(module)] : "unknown";
}

const char* name(Level level) noexcept {
    return levels[static_cast<std::size_t>(level)];
}

Module parse_module(std::string_view text) noexcept {
    for (std::size_t i = 0; i < modules.size(); ++i)
        if (text == modules[i])
            return static_cast<Module>(i);
    return Module::Count;
}

Level parse_level(std::string_view text) noexcept {
    for (std::size_t i = 1; i < levels.size(); ++i)
        if (text == levels[i])
            return static_cast<Level>(i);
    return Level::Inherit;
}

bool started() noexcept {
    return attempted;
}

void attach_host(bool (*host_enabled)(unsigned, unsigned),
                 void (*emit)(unsigned, unsigned, const char*)) noexcept {
    if (attempted || !host_enabled || !emit)
        return;
    attempted = true;
    host_emit = emit;
    // Settings are fixed for a session. Disabled events stay entirely local.
    for (unsigned i = 0; i < thresholds.size(); ++i) {
        for (unsigned level = static_cast<unsigned>(Level::Trace);
             level <= static_cast<unsigned>(Level::Error); ++level) {
            if (host_enabled(i, level)) {
                thresholds[i].store(static_cast<Level>(level), std::memory_order_relaxed);
                break;
            }
        }
    }
}

void detach_host() noexcept {
    if (!host_emit)
        return;
    disable();
    host_emit = nullptr;
    attempted = false;
}

void start(const std::filesystem::path& directory, const Settings& settings,
           const char* title) noexcept {
    if (attempted)
        return;
    attempted = true;
    if (!settings.enabled)
        return;
    try {
        auto next = std::make_unique<Writer>();
        if (!next->sink.open(directory))
            return;
        for (std::size_t i = 0; i < thresholds.size(); ++i) {
            const auto override_level = settings.modules[i];
            thresholds[i] = override_level == Level::Inherit ? settings.level : override_level;
        }
        writer = std::move(next);
        writer->worker = std::thread([target = writer.get()] {
            try {
                target->drain();
            } catch (...) {
                // An unavailable disk or worker must not take the game down.
            }
            disable();
        });
        detail::install_crash_handler(writer->sink.path(), settings.crash_dump);
#if defined(_M_IX86) || defined(__i386__)
        constexpr auto arch = "x86";
#elif defined(_M_X64) || defined(__x86_64__)
        constexpr auto arch = "x64";
#elif defined(_M_ARM64) || defined(__aarch64__)
        constexpr auto arch = "arm64";
#else
        constexpr auto arch = "other";
#endif
        DREAM_LOG_INFO(Core, "%s %s %s revision=%s", title ? title : "AW", arch, DREAM_BUILD,
                       DREAM_REVISION);
    } catch (...) {
        disable();
        writer.reset();
    }
}

Session::~Session() {
    if (host_emit)
        return;
    DREAM_LOG_INFO(Core, "Session ended");
    disable();
    writer.reset();
    attempted = false;
}

bool enabled(Module module, Level level) noexcept {
    if (module >= Module::Count || level > Level::Error)
        return false;
    const auto threshold =
        thresholds[static_cast<std::size_t>(module)].load(std::memory_order_relaxed);
    return threshold != Level::Inherit && level >= threshold;
}

void write(Module module, Level level, const char* format, ...) noexcept {
    if (!enabled(module, level))
        return;
    Record item{{}, level, module, {}};
    std::va_list args;
    va_start(args, format);
    std::vsnprintf(item.message, sizeof item.message, format, args);
    va_end(args);
    for (char* c = item.message; *c; ++c)
        if (*c == '\n' || *c == '\r')
            *c = ' ';
    try {
        if (host_emit) {
            host_emit(static_cast<unsigned>(module), static_cast<unsigned>(level), item.message);
            return;
        }
        item.time = system_clock::now();
        std::lock_guard guard(writer->mutex);
        auto& batch = *writer->pending;
        // Reserve the last few entries for faults even under heavy tracing.
        if (batch.used >= batch.records.size() - (level == Level::Error ? 0u : 8u)) {
            ++batch.dropped;
            return;
        }
        batch.records[batch.used++] = item;
        batch.urgent |= level == Level::Error;
        if (batch.urgent || batch.used == 1 || batch.used == 64)
            writer->wake.notify_one();
    } catch (...) {
        // Best effort only, including from an existing exception handler.
    }
}
}  // namespace dream::log
