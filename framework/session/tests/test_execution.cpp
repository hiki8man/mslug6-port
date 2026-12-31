#include <array>
#include <memory>
#include <stdexcept>
#include <string>

#include "dream/runtime/sdk.h"

#include "doctest.h"
#include "rom/rom_setup.h"
#include "session/boot_profile.h"
#include "session/execution.h"
#include "session/game_profile.h"

namespace {
using namespace dream;
using namespace dream::boot;

TEST_CASE("local and negotiated boots share the board setup and restore SDK policy") {
    constexpr auto entry = 0x8c010000u;
    constexpr std::array<aw::CartChip, 1> chips{{{"test", 0, 128}}};
    const std::array<std::shared_ptr<const std::uint8_t[]>, 1> data{
        std::make_shared<std::uint8_t[]>(128)};
    const rom::Cartridge cart{{}, 0, 0, 4, "test.bin"};
    GameProfile game{};
    game.id = "test";
    game.cart = chips;
    game.cartridge = &cart;
    auto bound = std::make_shared<aw::CartImage>();
    std::string error;
    REQUIRE(bound->bind(chips, data, {}, error));
    auto prepared = std::make_shared<rom::PreparedCartridge>();
    prepared->program = {0x0b, 0, 0x09, 0};
    prepared->image = bound;
    BootProfile profile;
    profile.cartridge = prepared;
    profile.config.atomiswave.emplace();
    profile.config.load_address = profile.config.link_address = profile.config.entry = entry;
    BootOptions opt;
    opt.no_audio = true;
    opt.spin_skip = false;
    Patches patches({});
    std::unique_ptr<aw::Machine> board;
    const auto modules = native::sdk::module_overrides();
    const bool was_native = native::is_enabled();
#ifdef DREAM_NETPLAY
    struct Observer final : mem::WriteWatch {
        WriteWatch* previous = current();
        unsigned copies = 0;
        void capture(mem::Bank, unsigned) override { ++copies; }
        ~Observer() { active = previous; }
    } observer;
    SUBCASE("ordinary session") {}
    SUBCASE("a write observer was installed before boot") {
        mem::WriteWatch::active = &observer;
    }
#endif
    for (bool online : {false, true}) {
        opt.no_native = !online;
        session::Execution execution;
        auto machine = std::make_unique<BootMachine>();
        REQUIRE(execution.start(*machine, opt, profile, patches, game, board, 100u, 0,
                                online ? std::optional{modules} : std::nullopt));
        CHECK(machine->sys.memory.read16(entry) == 0x000b);
        CHECK_FALSE(machine->sys.memory.spin_skip);
#ifdef DREAM_NETPLAY
        auto& memory = machine->sys.memory;
        const bool observed = mem::WriteWatch::current() == &observer;
        // The same write guard is used by translated writes through all three RAM mirrors.
        for (auto addr : {0x8c0000fcu, 0xac0000fcu, 0x0c0000fcu}) {
            CHECK((memory.ram_group<4, 4, true>(addr) != nullptr) == (!online && !observed));
            CHECK((memory.ram_group<8, 4, true>(addr) == nullptr));
        }
        if (observed) {
            std::uint64_t seen = 0;
            const auto before = observer.copies;
            auto& ram_range = observer.ranges[static_cast<unsigned>(mem::Bank::Ram)];
            ram_range = {memory.ram(), mem::WriteWatch::block, &seen};
            memory.write32(0x8c0000fcu, 1);
            memory.write32(0xac0000fcu, 2);
            ram_range = {};
            CHECK(observer.copies == before + 1);
        }
        memory.hash_writes = true;
        CHECK((memory.ram_group<4, 4, true>(entry) == nullptr));
        memory.hash_writes = false;
        memory.journaling = true;
        CHECK((memory.ram_group<4, 4, true>(entry) == nullptr));
        memory.journaling = false;
#endif
        CHECK(native::is_enabled() == online);
        CHECK_THROWS_AS(execution.start(*machine, opt, profile, patches, game, board, 100u, 0),
                        std::logic_error);
        machine.reset();
        board.reset();
    }
    CHECK(native::is_enabled() == was_native);
}

TEST_CASE("a module change after agreement is rejected before guest execution") {
    using native::sdk::Module;
    const auto agreed = native::sdk::module_overrides();
    const auto initial = native::sdk::configured(Module::Timer);
    GameProfile game{};
    game.set_native = [](bool) {
        native::sdk::set_enabled(Module::Timer, !native::sdk::configured(Module::Timer));
    };
    Patches patches({});
    BootProfile profile;
    BootOptions opt;
    std::unique_ptr<aw::Machine> board;
    session::Execution execution;
    auto machine = std::make_unique<BootMachine>();
    CHECK_THROWS_AS(execution.start(*machine, opt, profile, patches, game, board, 0u, 0, agreed),
                    std::runtime_error);
    native::sdk::set_enabled(Module::Timer, initial);
    CHECK_FALSE(board);
}

}  // namespace
