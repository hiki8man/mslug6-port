#include "dream/runtime/sdk.h"

#include <cstdio>
#include <cstdlib>

namespace dream::native {
namespace {
using sdk::Module;
using namespace std::literals;
constexpr std::array names{"ninja"sv,   "audio"sv,     "kamui"sv,  "fiber"sv,
                           "manager"sv, "sy_memory"sv, "shc"sv,    "timer"sv,
                           "system"sv,  "helpers"sv,   "manatee"sv};
static_assert(names.size() == sdk::module_count && names.size() < 31);
constexpr std::uint32_t master = 1u << 31;
constexpr std::uint32_t bit(Module module) {
    return 1u << static_cast<unsigned>(module);
}
constexpr std::uint32_t module_bits = (1u << names.size()) - 1u;
constexpr std::uint32_t default_modules = module_bits & ~bit(Module::Manatee);

bool requested(const char* key) {
    const auto* value = std::getenv(key);
    return value && std::string_view(value) == "1";
}

std::uint32_t startup_mask() {
    auto mask = master | default_modules;
    if (requested("DREAM_ARM7_MANATEE"))
        mask |= bit(Module::Manatee);
    const char* env = std::getenv("DREAM_SDK_MODULES");
    std::string_view list = env ? env : "";
    while (!list.empty()) {
        const auto end = list.find(',');
        const auto item = list.substr(0, end);
        bool known = false;
        if (item.size() > 1 && (item.front() == '-' || item.front() == '+')) {
            for (std::size_t i = 0; i < names.size(); ++i) {
                if (item.substr(1) != names[i])
                    continue;
                const auto flag = 1u << i;
                mask = item.front() == '+' ? mask | flag : mask & ~flag;
                known = true;
                break;
            }
        }
        if (!known)
            std::fprintf(stderr, "Ignored invalid DREAM_SDK_MODULES item '%.*s'\n",
                         static_cast<int>(item.size()), item.data());
        if (end == list.npos)
            break;
        list.remove_prefix(end + 1);
    }
    return mask;
}

std::atomic<std::uint32_t> policy{startup_mask()};
struct Counter {
    std::atomic<std::uint64_t> attempts{0}, hits{0};
};
std::array<Counter, sdk::module_count> counters{};

void change(std::uint32_t flag, bool on) noexcept {
    if (on)
        policy.fetch_or(flag, std::memory_order_relaxed);
    else
        policy.fetch_and(~flag, std::memory_order_relaxed);
}
}  // namespace

void set_enabled(bool value) noexcept {
    change(master, value);
}
bool is_enabled() noexcept {
    return (policy.load(std::memory_order_relaxed) & master) != 0;
}

namespace sdk {
std::string_view name(Module module) noexcept {
    auto i = static_cast<std::size_t>(module);
    return i < names.size() ? names[i] : std::string_view{};
}

void set_enabled(Module module, bool value) noexcept {
    if (module < Module::Count)
        change(bit(module), value);
}

bool configured(Module module) noexcept {
    return module < Module::Count && (policy.load(std::memory_order_relaxed) & bit(module)) != 0;
}

std::uint32_t module_overrides() noexcept {
    return (policy.load(std::memory_order_relaxed) & module_bits) ^ default_modules;
}

bool enabled(Module module) noexcept {
    if (module >= Module::Count)
        return false;
    auto flags = master | bit(module);
    return (policy.load(std::memory_order_relaxed) & flags) == flags;
}

namespace detail {
std::atomic<bool> counting{requested("DREAM_SDK_STATS")};
void count_attempt(Module module) noexcept {
    if (module < Module::Count)
        counters[static_cast<std::size_t>(module)].attempts.fetch_add(1, std::memory_order_relaxed);
}
void count_hit(Module module) noexcept {
    if (module < Module::Count)
        counters[static_cast<std::size_t>(module)].hits.fetch_add(1, std::memory_order_relaxed);
}
}  // namespace detail

Totals totals(Module module) noexcept {
    if (module >= Module::Count)
        return {};
    const auto& c = counters[static_cast<std::size_t>(module)];
    return {c.attempts.load(std::memory_order_relaxed), c.hits.load(std::memory_order_relaxed)};
}

void set_counting(bool value) noexcept {
    detail::counting.store(value, std::memory_order_relaxed);
}

Session::Session(bool on, void (*configure_game)(bool))
    : report_(detail::counting.load(std::memory_order_relaxed)), previous_(is_enabled()) {
    if (report_)
        for (std::size_t i = 0; i < module_count; ++i) before_[i] = totals(static_cast<Module>(i));
    native::set_enabled(on);
    if (configure_game)
        configure_game(on);
    // An adapter may opt out even during a normal boot. It cannot defeat
    // the user's explicit request for translated code.
    if (!on)
        native::set_enabled(false);
}

Session::~Session() {
    if (report_) {
        for (std::size_t i = 0; i < module_count; ++i) {
            const auto module = static_cast<Module>(i);
            auto t = totals(module);
            auto calls = t.attempts - before_[i].attempts;
            auto hits = t.hits - before_[i].hits;
            std::fprintf(stderr,
                         "SDK module=%s enabled=%d attempts=%llu hits=%llu fallbacks=%llu\n",
                         names[i].data(), enabled(module), static_cast<unsigned long long>(calls),
                         static_cast<unsigned long long>(hits),
                         static_cast<unsigned long long>(calls - hits));
        }
    }
    native::set_enabled(previous_);
}
}  // namespace sdk
}  // namespace dream::native
