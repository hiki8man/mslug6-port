#include "session/fallback_report.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <locale>
#include <set>
#include <string>

#include "dream/translator/config/candidates.h"

#include "session/boot_profile.h"
#include "session/discovery.h"

namespace dream::boot {
namespace {
namespace fs = std::filesystem;
namespace diag = translator::diagnostics;

// Concurrent peers and repeated boots may finish in the same millisecond.
fs::path reserve_directory(const BootProfile& profile, std::uint64_t hash) {
    char suffix[24];
    std::snprintf(suffix, sizeof suffix, "-%016llx", static_cast<unsigned long long>(hash));
    const auto root =
        profile.settings_path.parent_path() / "discovery" / (profile.config.id + suffix);
    fs::create_directories(root);
    using namespace std::chrono;
    const auto stamp = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    for (unsigned i = 0; i < 1024; ++i) {
        const auto dir = root / (std::to_string(stamp) + "-" + std::to_string(i));
        if (fs::create_directory(dir))
            return dir;
    }
    return {};
}

}  // namespace

void FallbackReport::attach(System& sys, const BootProfile& profile, std::span<const char> image,
                            bool online) {
#ifndef DREAM_DEV_INTERPRETER
    // A portable release only needs the compact miss log. Keep detailed
    // candidates for explicit developer configs.
    if (profile.cartridge)
        return;
#endif
    if (sys_)
        return;
    decltype(previous_miss_) observe = [this](std::uint32_t target, std::uint32_t from,
                                              bool resume) {
        try {
            miss({target, resume}, from);
        } catch (...) {
            ++dropped_;
        }
        if (previous_miss_)
            previous_miss_(target, from, resume);
    };
    decltype(previous_complete_) complete = [this](std::uint32_t target, bool resume,
                                                   std::uint64_t instructions) {
        // Nested interpreted calls are hits. Charge instructions to the enclosing
        // interpreter run exactly once, including work before an unwind.
        const auto it = records_.find({target, resume});
        if (it != records_.end()) {
            ++it->second.runs;
            it->second.instructions += instructions;
        }
        if (previous_complete_)
            previous_complete_(target, resume, instructions);
    };
    sys_ = &sys;
    profile_ = &profile;
    image_ = image;
    online_ = online;
    previous_miss_ = std::exchange(sys.on_translation_miss, std::move(observe));
    previous_complete_ = std::exchange(sys.on_fallback_complete, std::move(complete));
}

void FallbackReport::miss(Key key, std::uint32_t from) {
    if (records_.size() == diag::max_records && !records_.contains(key)) {
        ++dropped_;
        return;
    }
    auto& r = records_[key];
    if (!r.hits++)
        r.first_from = from;
    r.last_from = from;
    const auto target = key.first;
    const auto base = profile_->config.link_address;
    if (r.changed || !discovery_entry(target, base, image_.size(), {}))
        return;
    // Inspect RAM directly, without guest reads or MMIO. Recheck the entry on
    // every hit so a later overlay can invalidate an earlier static candidate.
    const auto offset = image_address(target, base) - base;
    const auto ram = target & (mem::DcMemory::kRamSize - 1u);
    const auto n = std::min<std::size_t>(64, image_.size() - offset);
    r.changed = n > mem::DcMemory::kRamSize - ram ||
                std::memcmp(sys_->memory.ram() + ram, image_.data() + offset, n) != 0;
}

bool FallbackReport::write() const {
    const auto& cfg = profile_->config;
    const auto hash = diag::fingerprint(image_.data(), image_.size());
    const auto dir = reserve_directory(*profile_, hash);
    if (dir.empty())
        return false;
    const auto header = diag::candidate_header(cfg, image_.size(), hash);
    std::set<std::uint32_t> changed, seeds;
    for (const auto& [key, rec] : records_)
        if (rec.changed)
            changed.insert(image_address(key.first, cfg.link_address));
    std::ofstream csv(dir / "fallback.csv");
    csv.imbue(std::locale::classic());
    csv << header << "\n# mode=" << (online_ ? "netplay" : "offline") << " dropped=" << dropped_
        << "\nkind,target,link,first_from,last_from,hits,runs,instructions,status\n";
    for (const auto& [key, rec] : records_) {
        const auto [target, resume] = key;
        const auto link = image_address(target, cfg.link_address);
        const char* status;
        if (!discovery_entry(target, cfg.link_address, image_.size(), {}))
            status = "outside_or_invalid";
        else if (changed.contains(link))
            status = "changed";
        else if (resume)
            status = "continuation";
        else if (!diag::candidate_allowed(cfg, image_.size(), link))
            status = "configured";
        else if (dropped_)
            status = "incomplete";
        else {
            status = "candidate";
            seeds.insert(link);
        }
        csv << (resume ? "resume" : "call") << ",0x" << std::hex << target << ",0x" << link << ",0x"
            << rec.first_from << ",0x" << rec.last_from << ',' << std::dec << rec.hits << ','
            << rec.runs << ',' << rec.instructions << ',' << status << '\n';
    }
    csv.close();
    if (!csv)
        return false;
    if (seeds.empty())
        return true;
    const auto path = dir / "candidates.toml";
    std::ofstream out(path);
    out.imbue(std::locale::classic());
    out << header << "\n[functions]\nextra = [\n";
    for (auto link : seeds) out << "    0x" << std::hex << link << ",\n";
    out << "]\n";
    out.close();
    if (!out)
        return false;
    return true;
}

FallbackReport::~FallbackReport() {
    if (!sys_)
        return;
    sys_->on_translation_miss = std::move(previous_miss_);
    sys_->on_fallback_complete = std::move(previous_complete_);
    if (records_.empty() && !dropped_)
        return;
    try {
        if (write())
            return;
    } catch (...) {
        // Diagnostics must not interrupt shutdown, including guest faults.
    }
    std::fprintf(stderr, "could not write local SH-4 fallback report\n");
}

}  // namespace dream::boot
