#include "session/miss_log.h"

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>

#include "dream/runtime/system.h"
#include "dream/translator/config/candidates.h"

#include "aw/atomic_file.h"
#include "session/boot_profile.h"
#include "session/discovery.h"
#include "session/translation_identity.h"
#include "state/writer_lock.h"

namespace dream::boot {
namespace {
namespace fs = std::filesystem;
namespace diag = translator::diagnostics;
constexpr std::string_view columns = "type\ttarget\tlink\tfrom\thits\n";
constexpr std::size_t limit = 8 * 1024 * 1024;

std::string header(const translator::GameConfig& cfg, std::span<const char> image) {
    Fingerprint plan;
    plan.word(cfg.entry);
    plan.word(cfg.link_address);
    plan.word(cfg.load_address);
    add_translation_plan(plan, cfg);
    char meta[80];
    std::snprintf(meta, sizeof meta, " program=%016llx translation=%016llx\n",
                  static_cast<unsigned long long>(diag::fingerprint(image.data(), image.size())),
                  static_cast<unsigned long long>(plan.value));
    return "# game=" + cfg.id + meta + std::string(columns);
}

bool publish(const fs::path& dest, const std::string& text) {
    if (text.size() > limit)
        return false;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(text.data());
    return aw::detail::replace_file(dest, {bytes, text.size()});
}

std::uint64_t sum(std::uint64_t a, std::uint64_t b) {
    return a + (std::min)(b, (std::numeric_limits<std::uint64_t>::max)() - a);
}

// Only edit our section. A row's first caller survives subsequent sessions.
bool merge(std::string& text, std::string_view id, std::uint32_t target, std::uint32_t link,
           std::uint32_t from, bool resume, std::uint64_t hits) {
    auto start = text.find(id);
    if (start == std::string::npos) {
        start = text.size();
        text += id;
    }
    start += id.size();
    auto end = text.find("# game=", start);
    if (end == std::string::npos)
        end = text.size();
    char key[48];
    std::snprintf(key, sizeof key, "\n%s\t0x%08x\t0x%08x\t", resume ? "resume" : "call", target,
                  link);
    auto at = text.find(key, start - 1);
    if (at == std::string::npos || at >= end) {
        char row[96];
        std::snprintf(row, sizeof row, "%s0x%08x\t%llu\n", key + 1, from,
                      static_cast<unsigned long long>(hits));
        text.insert(end, row);
        return true;
    }
    auto last = text.find('\n', at + 1);
    auto tab = text.find('\t', at + std::string_view(key).size());
    if (last >= end || tab >= last)
        return false;
    std::uint64_t previous{};
    const auto* p = text.data();
    auto result = std::from_chars(p + tab + 1, p + last, previous);
    if (result.ec != std::errc{} || result.ptr != p + last)
        return false;
    text.replace(tab + 1, last - tab - 1, std::to_string(sum(previous, hits)));
    return true;
}
}  // namespace

TranslationMissLog::TranslationMissLog(System& sys, const BootProfile& profile,
                                       std::span<const char> image)
    : sys_(sys), profile_(profile), image_(image) {
    previous_ = std::exchange(sys.on_translation_miss,
                              [this](std::uint32_t target, std::uint32_t from, bool resume) {
                                  try {
                                      record({target, resume}, from);
                                  } catch (...) {
                                      // Preserve other observers even on a host allocation failure.
                                  }
                                  if (previous_)
                                      previous_(target, from, resume);
                              });
}

TranslationMissLog::~TranslationMissLog() {
    sys_.on_translation_miss = std::move(previous_);
    flush(true);
}

void TranslationMissLog::record(Key key, std::uint32_t from) {
    if (counts_.size() >= diag::max_records && !counts_.contains(key))
        return;
    auto [it, first] = counts_.try_emplace(key, Count{from, 0});
    it->second.pending = sum(it->second.pending, 1);
    dirty_ = true;
    if (first)
        flush(false);
}

void TranslationMissLog::flush(bool closing) noexcept {
    if (!dirty_ || profile_.settings_path.empty())
        return;
    try {
        const auto& cfg = profile_.config;
        if (cfg.id.empty() || cfg.id.find_first_of("/\\\n\r\t") != std::string::npos)
            return;
        if (identity_.empty())
            identity_ = header(cfg, image_);
        const auto dir = profile_.logs_dir();
        fs::create_directories(dir);
        // A busy observer retries its outstanding deltas on teardown.
        WriterLock guard(dir, L"Local\\AW.TranslationMissLog.v1", closing);
        if (!guard.locked)
            return;
        const auto path = dir / "miss_func.tsv";
        std::string text;
        if (fs::exists(path)) {
            const auto bytes = fs::file_size(path);
            if (bytes > limit)
                return;
            text.resize(static_cast<std::size_t>(bytes));
            std::ifstream in(path, std::ios::binary);
            if (!in.read(text.data(), static_cast<std::streamsize>(bytes)) ||
                (!text.empty() && (!text.starts_with("# game=") || text.back() != '\n' ||
                                   text.find(columns) == std::string::npos)))
                return;
        }
        for (const auto& [key, count] : counts_) {
            const auto link = image_address(key.first, cfg.link_address);
            if (count.pending &&
                !merge(text, identity_, key.first, link, count.from, key.second, count.pending))
                return;
        }
        if (publish(path, text)) {
            for (auto& entry : counts_) entry.second.pending = 0;
            dirty_ = false;
        }
    } catch (...) {
        // Missing or read-only diagnostic storage must not alter guest execution.
    }
}

}  // namespace dream::boot
