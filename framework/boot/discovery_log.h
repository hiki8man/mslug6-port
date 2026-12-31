#pragma once

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "dream/runtime/system.h"

#include "boot/boot.h"
#include "session/boot_profile.h"
#include "session/discovery.h"

namespace dream::boot {

// One directory per boot. A board reset or a second run must not erase earlier discoveries.
// This observer is host-only and never participates in checkpoints or guest timing.
class DiscoveryLog {
public:
    void attach(System& sys, const GameProfile& game, const BootProfile& profile,
                std::size_t image_size, std::uint64_t prior_frames,
                std::optional<std::filesystem::path> output_dir = std::nullopt) {
        using namespace std::chrono;
        const auto now = duration_cast<milliseconds>(system_clock::now().time_since_epoch());
        dir_ = output_dir.value_or(profile.settings_path.parent_path()) / "discovery" /
               std::to_string(now.count());
        std::error_code ec;
        std::filesystem::create_directories(dir_, ec);
        if (!ec)
            log_.open(dir_ / "missing_functions.log", std::ios::app);
        if (ec || !log_) {
            std::fprintf(stderr, "cannot open translation discovery log\n");
            if (!sys.memory.observer)
                return;
        }
        system_ = &sys;
        log_ << "game=" << game.id << " prior_frames=" << prior_frames << '\n' << std::flush;
        sys.on_translation_miss = [this, &sys, &game, &cfg = profile.config, image_size,
                                   prior_frames](std::uint32_t target, std::uint32_t from,
                                                 bool resume) {
            const auto link = image_address(target, cfg.link_address);
            if (!seen_.emplace(link, resume).second)
                return;
            if (sys.memory.observer)
                sys.memory.observer->transfer(from, target, resume ? 'u' : 'm');
            char line[192];
            std::snprintf(line, sizeof line,
                          "%s target=0x%08X from=0x%08X pr=0x%08X frame=%llu cycles=%llu",
                          resume ? "resume" : "call", target, from, sys.ctx.pr,
                          static_cast<unsigned long long>(prior_frames + sys.spg.frames()),
                          static_cast<unsigned long long>(sys.ctx.cycles));
            log_ << line;
            if (game.scene_id)
                log_ << " resource=" << game.scene_id(sys.memory);
            log_ << '\n' << std::flush;

            // A continuation may point into a function. Keep it in the raw log only.
            if (resume ||
                !discovery_entry(target, cfg.link_address, image_size, cfg.extra_functions))
                return;
            seeds_.insert(link);
            if (sys.memory.observer)
                sys.memory.observer->transfer(from, link, 's');
            if (!log_)
                return;
            std::ofstream out(dir_ / "missing_functions.toml");
            out << "# Merge these candidates into the existing [functions].extra list.\n"
                   "[functions]\nextra = [\n";
            for (auto entry : seeds_) {
                std::snprintf(line, sizeof line, "    0x%08X,\n", entry);
                out << line;
            }
            out << "]\n";
            out.close();
            if (!out)
                log_ << "failed to write missing_functions.toml\n" << std::flush;
        };
    }

    ~DiscoveryLog() {
        if (!system_)
            return;
        system_->on_translation_miss = {};
        log_ << "finished hits=" << system_->untranslated.total() << " unique=" << seen_.size()
             << " candidates=" << seeds_.size()
             << " interpreted_instructions=" << system_->interpreted_instructions << '\n';
    }

private:
    System* system_ = nullptr;
    std::filesystem::path dir_;
    std::ofstream log_;
    std::set<std::pair<std::uint32_t, bool>> seen_;
    std::set<std::uint32_t> seeds_;
};

}  // namespace dream::boot
