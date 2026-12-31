#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "dream/runtime/sh4/abi.h"

#include "doctest.h"
#include "machine/control.h"
#include "machine/guest_run.h"
#include "machine/machine.h"
#include "machine/memory_slot.h"

namespace {

using namespace dream;
using namespace dream::boot;

constexpr std::uint32_t entry = 0x8c010000;
constexpr std::array<char, 4> program{0x0b, 0, 0x09, 0};  // RTS, NOP

TEST_CASE("machine boots an in-memory board and restores a device checkpoint without a launcher") {
    constexpr std::array<aw::CartChip, 1> chips{{{"test", 0, 128}}};
    const std::array<std::shared_ptr<const std::uint8_t[]>, 1> storage{
        std::make_shared<std::uint8_t[]>(128)};
    auto image = std::make_shared<aw::CartImage>();
    std::string error;
    REQUIRE(image->bind(chips, storage, {}, error));

    MachineConfig cfg;
    cfg.load_address = cfg.link_address = cfg.entry = entry;
    cfg.program = program;
    cfg.payload_size = static_cast<std::uint32_t>(program.size());
    cfg.atomiswave.emplace();
    cfg.atomiswave->chips = chips;
    cfg.atomiswave->image = image;
    cfg.presses = "a@7";
    cfg.no_audio = true;

    auto machine = std::make_unique<BootMachine>();
    Patches patches({});
    std::unique_ptr<aw::Machine> board;
    REQUIRE(machine->init(cfg, patches, board, 100u, 7));
    REQUIRE(board != nullptr);
    CHECK(machine->sys.memory.read16(entry) == 0x000b);
    CHECK(machine->aica_rtc->seconds() == 100);
    machine->sys.spg.on_vblank_out();
    CHECK(machine->tape->frame == 7);
    CHECK((machine->pad_ptr->state.buttons & maple::kA) == 0);

    // A synthetic entry exercises the real dispatch and stop boundary. No
    // translator, game adapter or generated function table is linked here.
    static const sh4::FunctionEntry fn{entry, [](sh4::Ctx&, Memory&) { throw StopRun{"test"}; }};
    sh4::register_functions(&fn, 1);
    GuestRun guest;
    guest.run(*machine, entry);
    CHECK(guest.rc == 0);
    CHECK(std::string_view(guest.stop) == "test");

    constexpr auto devices = Checkpoint::Scope::Devices;
    constexpr auto layout = MemorySlot::Layout::Netplay;
    const MemorySlot snapshot(*machine, *board, patches, nullptr, entry, {}, devices, layout);
    CHECK(snapshot.button_offsets()[0] < snapshot.button_offsets()[1]);
    machine->aica_rtc->tick();
    machine->pad_ptr->state.buttons = 0xffff;
    const MemorySlot loaded(*machine, *board, patches, nullptr, entry + 2, snapshot.image(),
                            devices, layout);
    std::uint32_t pc = 0;
    loaded.restore(pc);
    CHECK(pc == entry);
    CHECK(machine->aica_rtc->seconds() == 100);
    CHECK((machine->pad_ptr->state.buttons & maple::kA) == 0);
}

}  // namespace
