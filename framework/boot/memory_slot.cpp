#include "boot/memory_slot.h"

#include "dream/runtime/sh4/dispatch.h"

#include "boot/boot.h"
#include "boot/boot_machine.h"
#include "rom/rom_setup.h"

namespace dream::boot {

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
    : state_(std::move(source), scope == Checkpoint::Scope::Full ? 36u << 20 : 3u << 20, scope),
      next_pc_(state_.value(next_pc)) {
    state_.require((next_pc_ & 1u) == 0 && Memory::is_fast_ram(next_pc_));
    m.sys.capture(state_);
    sh4::capture_dispatch(state_);
    m.bios.capture(state_);
    m.pvr.capture(state_);
    m.dmac.capture(state_);
    m.sysblock.capture(state_);
    m.g2.capture(state_);
    for (auto* file : {&m.g1, &m.pvrdma, &m.dma_triggers, &m.bsc, &m.ubc, &m.cpg, &m.rtc})
        file->capture(state_);
    m.maple.capture(state_);
    if (scope == Checkpoint::Scope::Devices && !state_.reading()) {
        // keep() appends both complete ControllerState values in order. Earlier
        // variable-size fields can move them between steps, even within one run.
        using Pad = BootMachine::Pad;
        static_assert(std::is_standard_layout_v<Pad> &&
                      std::is_same_v<decltype(Pad::buttons), std::uint16_t>);
        const auto first = state_.image()->size() + offsetof(Pad, buttons);
        button_offsets_ = {first, first + sizeof(Pad)};
    }
    state_.keep(m.pad_ptr->state, m.pad_b_ptr->state);
    // Match the original x64 peer format without changing existing local saves.
    if (layout == Layout::Netplay) {
        const auto next = state_.value(std::uint64_t{m.replay_next});
        if constexpr (sizeof(std::size_t) < sizeof(next))
            state_.require(next <= SIZE_MAX);
        state_.remember(m.replay_next, static_cast<std::size_t>(next));
    } else {
        state_.keep(m.replay_next);
    }
    using aica::EnvelopeLayout;
    const auto bind_tail = [&](EnvelopeLayout format) {
        m.aica.capture(state_, format);
        m.aica_rtc->capture(state_);
        board.capture(state_);
        patches.capture(state_);
        if (game.capture_state)
            game.capture_state(state_);
    };
    if (layout == Layout::Netplay) {
        bind_tail(EnvelopeLayout::WithRate);
    } else if (!state_.reading()) {
        bind_tail(EnvelopeLayout::Compact);
    } else if (!state_.try_read_tail([&] { bind_tail(EnvelopeLayout::Compact); })) {
        // The short-lived 32-byte AEG format used the same local slot identity.
        bind_tail(EnvelopeLayout::WithRate);
    }
    state_.finish();
    // Keep guest-visible latched inputs but don't replay host key transitions.
    state_.on_restore([&m] {
        m.socd_p1.reset();
        m.socd_p2.reset();
    });
}

void MemorySlot::restore(std::uint32_t& next_pc) const {
    state_.restore();
    next_pc = next_pc_;
}

}  // namespace dream::boot
