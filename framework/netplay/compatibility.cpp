#include "netplay/compatibility.h"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

#include "dream/log.h"
#include "dream/runtime/sh4/translation_plan.h"
#include "dream/translator/config/game_config.h"

#include "boot/boot.h"
#include "rom/rom_setup.h"

namespace dream::netplay {
namespace {
constexpr std::uint32_t interpreter_mode = 2;

// Encode values explicitly, without native struct padding, paths or display strings.
struct Fingerprint {
    std::uint64_t value = 14695981039346656037ull;

    void byte(std::uint8_t v) { value = (value ^ v) * 1099511628211ull; }
    void word(std::uint32_t v) {
        for (unsigned shift = 0; shift < 32; shift += 8)
            byte(static_cast<std::uint8_t>(v >> shift));
    }
    void text(std::string_view s) {
        word(static_cast<std::uint32_t>(s.size()));
        for (unsigned char ch : s)
            byte(ch);
    }
    void addresses(std::vector<std::uint32_t> values) {
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
        word(static_cast<std::uint32_t>(values.size()));
        for (auto address : values)
            word(address);
    }
};

// Discovery seeds can come from different local files. Compare their semantics
// and the functions actually registered, never object bytes or host pointers.
void add_translation_plan(Fingerprint& id, const translator::GameConfig& cfg) {
    id.text("aw.sh4.plan.v1");
    id.byte(cfg.pointers);
    id.byte(cfg.sweep);
    id.addresses(cfg.extra_functions);
    id.addresses(cfg.exclude);
    for (const auto* bindings : {&cfg.hle, &cfg.hooks}) {
        id.word(static_cast<std::uint32_t>(bindings->size()));
        for (const auto& [address, name] : *bindings) {
            id.word(address);
            id.text(name);
        }
    }
    id.word(static_cast<std::uint32_t>(cfg.relocations.size()));
    for (const auto& r : cfg.relocations) {
        id.word(r.source);
        id.word(r.size);
        id.word(r.dest);
        id.byte(r.no_fold);
        id.byte(r.overlay);
        id.addresses(r.entries);
    }

    const auto plan = sh4::translation_plan();
    // Link order can differ for overlay entries sharing a physical address.
    std::vector<std::uint64_t> entries;
    entries.reserve(plan.entries.size());
    for (const auto& fn : plan.entries) {
        if (!sh4::is_translation(fn))
            continue;
        Fingerprint entry;
        entry.word(fn.address);
        entry.word(fn.end);
        entry.byte(fn.resume != nullptr);
        entry.byte(fn.signature != nullptr);
        entry.word(fn.signature_words);
        for (std::uint32_t i = 0; i < fn.signature_words; ++i)
            entry.word(fn.signature[i]);
        entries.push_back(entry.value);
    }
    std::sort(entries.begin(), entries.end());
    id.word(static_cast<std::uint32_t>(entries.size()));
    for (auto entry : entries) {
        id.word(static_cast<std::uint32_t>(entry));
        id.word(static_cast<std::uint32_t>(entry >> 32));
    }
    id.word(static_cast<std::uint32_t>(plan.routes.size()));
    for (const auto& [pc, owner] : plan.routes) {
        id.word(pc);
        id.word(owner);
    }
    id.word(plan.hidden_lo);
    id.word(plan.hidden_hi);
    id.word(static_cast<std::uint32_t>(plan.hidden.size()));
    for (const auto& [lo, hi] : plan.hidden) {
        id.word(lo);
        id.word(hi);
    }
}

std::uint64_t cartridge_id(const boot::GameProfile& game, const translator::GameConfig& cfg) {
    if (!game.cartridge || !cfg.atomiswave || cfg.id != game.id || cfg.disc_image)
        throw std::invalid_argument("invalid netplay cartridge profile");
    const auto& cart = *game.cartridge;
    Fingerprint id;
    id.text(game.id);
    id.word(cfg.entry);
    id.word(cfg.load_address);
    id.word(cfg.link_address);
    // The HLE fallback maps several distinct region codes to the same locale.
    id.text(cfg.region);
    id.byte(cart.key);
    id.word(cart.payload_offset);
    id.word(cart.payload_size);
    bool extended_layout = cart.region_size || cart.fill;
    for (const auto& chip : cart.chips) {
        id.word(chip.offset);
        id.word(chip.size);
        id.word(chip.expected_crc);
        if (chip.visible_size() != chip.size)
            extended_layout = true;
    }
    // Preserve existing fingerprints for legacy boards. The same raw files can
    // produce different guest reads when a suffix is hidden or a hole is filled.
    if (extended_layout) {
        id.word(cart.region_size);
        id.byte(cart.fill);
        for (const auto& chip : cart.chips)
            id.word(chip.visible_size());
    }
    return id.value;
}

Compatibility identify(const boot::GameProfile& game, const translator::GameConfig& cfg,
                       std::uint32_t game_revision, std::uint32_t rules_revision,
                       std::uint32_t program_crc, std::span<const std::string_view> patches) {
    Compatibility result;
    result.game = game_revision;
    result.rules = rules_revision;
    result.program_crc = program_crc;
    // Window checkpoints carry sprite metadata. The interpreter also changes dispatch.
#ifdef DREAM_WITH_RENDERER
    result.mode |= 1;
#endif
#if defined(DREAM_RUNTIME_INTERPRETER) || defined(DREAM_DEV_INTERPRETER)
    result.mode |= interpreter_mode;
#endif
    result.cartridge = cartridge_id(game, cfg);
    Fingerprint enabled;
    // Keep the original wire layout and strict static-build fingerprint.
    if (result.mode & interpreter_mode) {
        add_translation_plan(enabled, cfg);
        enabled.word(static_cast<std::uint32_t>(patches.size()));
    }
    for (auto key : patches)
        enabled.text(key);
    result.patches = enabled.value;
    return result;
}
}  // namespace

Compatibility linked_compatibility(const boot::GameProfile& game, std::uint32_t game_revision,
                                   std::uint32_t rules_revision, std::uint32_t program_crc,
                                   std::span<const std::string_view> patches) {
    translator::GameConfig cfg;
    std::string error;
    if (!game.embedded_config || !game_revision || !rules_revision ||
        !translator::parse_game_config(game.embedded_config, {}, cfg, error))
        throw std::invalid_argument("invalid netplay game profile");
    return identify(game, cfg, game_revision, rules_revision, program_crc, patches);
}

void verify_session_data(const boot::GameProfile& game, const translator::GameConfig& config,
                         const Compatibility& expected, std::span<const std::string_view> patches) {
    // SessionProfile has pinned dispatch. Check for changes since the lobby
    // offer, including an explicit local config overriding the embedded one.
    const auto actual = identify(game, config, expected.game, expected.rules, expected.program_crc,
                                 patches);
    if (actual.cartridge != expected.cartridge) {
        DREAM_LOG_ERROR(Netplay, "Local game settings differ from the linked cartridge");
        throw std::runtime_error("local game settings differ from the linked cartridge");
    }
    require_compatible(expected, actual);
    std::string error;
    if (!rom::verify_prepared(config.atomiswave->cart_dir, *game.cartridge, config.binary_path,
                              expected.program_crc, error)) {
        DREAM_LOG_ERROR(Netplay, "Local cartridge verification failed");
        throw std::runtime_error(error);
    }
}

void require_compatible(const Compatibility& local, const Compatibility& peer) {
    const auto reject = [](const char* reason) {
        DREAM_LOG_ERROR(Netplay, "%s", reason);
        throw std::runtime_error(reason);
    };
    if (local.protocol != peer.protocol)
        reject("netplay protocol mismatch");
    if (local.core != peer.core || local.mode != peer.mode)
        reject("simulation core or mode mismatch");
    if (!local.game || local.game != peer.game || local.program_crc != peer.program_crc ||
        local.cartridge != peer.cartridge)
        reject("game revision or cartridge mismatch");
    if (local.patches != peer.patches && (local.mode & interpreter_mode))
        reject("netplay translation plan or patches mismatch");
    if (!local.rules || local.rules != peer.rules || local.patches != peer.patches)
        reject("netplay rules or patches mismatch");
}

}  // namespace dream::netplay
