// Convert launch-time settings to the hardware and dispatch interfaces.
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <utility>

#include "machine/guest_run.h"
#include "machine/machine.h"
#include "machine/memory_slot.h"
#include "rom/rom_setup.h"
#include "session/boot_profile.h"
#include "session/game_profile.h"
#include "session/options.h"

namespace dream::boot {

bool BootMachine::init(const BootOptions& opt, const BootProfile& profile, Patches& patches,
                       const GameProfile& game, std::unique_ptr<aw::Machine>& atomiswave,
                       std::optional<std::uint32_t> rtc_seconds, std::uint64_t prior_frames) {
    const auto& src = profile.config;
    MachineConfig cfg;
    cfg.disc_image = src.disc_image;
    cfg.region = src.region;
    cfg.binary_path = src.binary_path;
    cfg.load_address = src.load_address;
    cfg.link_address = src.link_address;
    cfg.entry = src.entry;
    cfg.payload_size = game.cartridge ? game.cartridge->payload_size : 0u;
    if (profile.cartridge)
        cfg.program = std::span<const char>(profile.cartridge->program);
    if (src.atomiswave && game.cartridge) {
        const auto& assets = *src.atomiswave;
        cfg.atomiswave =
            MachineConfig::Cartridge{assets.cart_dir,
                                     assets.flash_path,
                                     assets.key,
                                     game.cart,
                                     game.cartridge->region(),
                                     profile.cartridge ? profile.cartridge->image : nullptr};
    }
    cfg.bios_image = opt.bios_image;
    cfg.flash_image = opt.flash_image;
    cfg.vmu = opt.vmu;
    cfg.presses = opt.presses;
    cfg.record_input = opt.record_input;
    cfg.replay_input = opt.replay_input;
    cfg.dump_ta = opt.dump_ta;
    cfg.dump_vram = opt.dump_vram;
    cfg.dump_ta_frame = opt.dump_ta_frame;
    cfg.dump_ta_at_frame = opt.dump_ta_at_frame;
    cfg.rtc_seed = opt.rtc_seed;
    cfg.no_create_vmu = opt.no_create_vmu;
    cfg.accurate_load = opt.accurate_load;
    cfg.stop_on_ta = opt.stop_on_ta;
    cfg.window_mode = opt.window_mode;
    cfg.audio = opt.audio;
    cfg.no_audio = opt.no_audio;
    cfg.record_wav = !opt.wav.empty();
    return init(cfg, patches, atomiswave, rtc_seconds, prior_frames);
}

void BootMachine::finish_io(const BootOptions& opt) {
    finish_recording(opt.record_input);
}

void GuestRun::execute(BootMachine& machine, const BootOptions& opt, std::uint32_t entry) {
    run(machine, entry, opt.interpret_all);
}

void install_capture_tags(BootMachine& machine, const GameProfile& game, const BootOptions& opt) {
    // Keep the optional host annotations alongside a selected TA capture for renderer diagnostics.
    if (game.capture_sprite_tags && game.enable_sprite_tags && !opt.dump_ta.empty() &&
        opt.dump_ta_at_frame && std::getenv("DREAM_DUMP_SPRITE_TAGS")) {
        game.enable_sprite_tags(true);
        auto dump = std::move(machine.pvr.on_render);
        machine.pvr.on_render = [&, dump = std::move(dump),
                                 captured = false](const auto& stream) mutable {
            if (dump)
                dump(stream);
            if (captured || machine.sys.spg.frames() < opt.dump_ta_at_frame)
                return;
            captured = true;
            const auto tags = game.capture_sprite_tags(stream);
            const auto path = opt.dump_ta + ".sprites";
            if (auto* file = std::fopen(path.c_str(), "wb")) {
                if (!tags.empty())
                    std::fwrite(tags.data(), sizeof(std::uint32_t), tags.size(), file);
                std::fclose(file);
            }
        };
    }
}

std::uint64_t MemorySlot::identity(const GameProfile& game) {
    // Bump the machine schema on any change to field layout or device semantics.
    // Bare register structs are only compatible within the same ABI.
    std::uint64_t hash = 14695981039346656037ull;
    const auto mix = [&](std::uint64_t value) { hash = (hash ^ value) * 1099511628211ull; };
    mix(1);
    mix(sizeof(std::size_t));
#ifdef _MSC_VER
    mix(_MSC_VER);
#elif defined(__clang__)
    mix(0x10000u + __clang_major__);
#else
    mix(0x20000u + __GNUC__);
#endif
    for (const char c : game.id) mix(static_cast<unsigned char>(c));
    if (game.embedded_config)
        for (const char c : std::string_view(game.embedded_config))
            mix(static_cast<unsigned char>(c));
    if (game.cartridge) {
        mix(game.cartridge->key);
        for (const auto& chip : game.cartridge->chips) {
            mix(chip.offset);
            mix(chip.size);
            mix(chip.expected_crc);
        }
    }
    mix(game.capture_state != nullptr);
    return hash;
}

MemorySlot::MemorySlot(BootMachine& m, aw::Machine& board, Patches& patches,
                       const GameProfile& game, std::uint32_t next_pc, Checkpoint::Image source,
                       Checkpoint::Scope scope, Layout layout)
    : MemorySlot(m, board, patches, game.capture_state, next_pc, std::move(source), scope, layout) {
}

}  // namespace dream::boot
