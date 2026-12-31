#include <ostream>
#include <thread>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/helpers.h"
#include "native/sdk.h"

namespace {
using namespace dream::native;
using sdk::Module;

TEST_CASE("SDK modules are independent and respect the master switch") {
    const bool manatee = sdk::enabled(Module::Manatee);
    sdk::set_enabled(Module::Manatee, true);
    for (unsigned i = 0; i < static_cast<unsigned>(Module::Count); ++i) {
        auto module = static_cast<Module>(i);
        sdk::set_enabled(module, false);
        for (unsigned j = 0; j < static_cast<unsigned>(Module::Count); ++j)
            CHECK(sdk::enabled(static_cast<Module>(j)) == (i != j));
        sdk::set_enabled(module, true);
    }
    sdk::set_enabled(Module::Manatee, manatee);
    sdk::set_enabled(Module::Count, true);
    CHECK_FALSE(sdk::enabled(Module::Count));
    CHECK_FALSE(sdk::enabled(static_cast<Module>(255)));
    sdk::set_enabled(Module::Kamui, false);
    CHECK_FALSE(sdk::enabled(Module::Kamui));
    CHECK(sdk::enabled(Module::Ninja));
    CHECK(sdk::enabled(Module::Audio));
    sdk::set_enabled(Module::Kamui, true);
    sdk::set_enabled(Module::Audio, false);
    CHECK(sdk::enabled(Module::Ninja));
    CHECK_FALSE(sdk::enabled(Module::Audio));
    sdk::set_enabled(Module::Audio, true);
    sdk::set_enabled(Module::Ninja, false);
    CHECK_FALSE(sdk::enabled(Module::Ninja));
    CHECK(sdk::enabled(Module::Audio));
    set_enabled(false);
    sdk::set_enabled(Module::Ninja, true);
    CHECK_FALSE(sdk::enabled(Module::Ninja));
    CHECK_FALSE(sdk::enabled(Module::Audio));
    CHECK_FALSE(sdk::enabled(Module::Kamui));
    set_enabled(true);
}

TEST_CASE("SDK session respects both adapter opt-out and an explicit native veto") {
    {
        sdk::Session session(true, [](bool) { set_enabled(false); });
        CHECK_FALSE(is_enabled());
    }
    CHECK(is_enabled());
    {
        sdk::Session session(false, [](bool) { set_enabled(true); });
        CHECK_FALSE(is_enabled());
    }
    CHECK(is_enabled());
}

TEST_CASE("SDK session honors the master switch even without a game hook") {
    using namespace dream;
    mem::DcMemory memory;
    sh4::Ctx cpu{};
    for (unsigned i = 0; i < sdk::module_count; ++i) {
        const auto label = sdk::name(static_cast<Module>(i));
        CHECK_FALSE(label.empty());
        for (unsigned j = 0; j < i; ++j) CHECK(label != sdk::name(static_cast<Module>(j)));
    }
    CHECK(sdk::name(Module::Count).empty());
    sdk::set_counting(true);
    const auto before = sdk::totals(Module::Helpers);
    cpu.r[0] = 2;
    cpu.r[1] = 8;
    {
        sdk::Session session(false, nullptr);
        CHECK_FALSE(udivsi3(cpu, memory));
        CHECK_FALSE(sdk::enabled(Module::Timer));
    }
    CHECK(is_enabled());
    CHECK(udivsi3(cpu, memory));
    sdk::set_counting(false);
    CHECK(udivsi3(cpu, memory));
    auto after = sdk::totals(Module::Helpers);
    CHECK(after.attempts == before.attempts + 2);
    CHECK(after.hits == before.hits + 1);
}

TEST_CASE("SDK counters are opt-in and distinguish attempts from hits") {
    enum class Reason { None, Budget, Count };
    sdk::Counts<Reason> counts{};
    auto reject = [](Reason* why) noexcept {
        if (why)
            *why = Reason::Budget;
        return false;
    };
    CHECK_FALSE(sdk::measure<Reason>(nullptr, reject));
    CHECK_FALSE(sdk::measure(&counts, reject));
    CHECK(sdk::measure(&counts, [](Reason*) noexcept { return true; }));
    CHECK(counts.attempts() == 2u);
    CHECK(counts.hits() == 1u);
}

TEST_CASE("Draw observers nest, are thread-local and work on the translated fallback") {
    struct Events {
        unsigned texture = 0, draws = 0;
        sdk::Draw last{};
    } events;
    const sdk::Draw draw{sdk::DrawFormat::TextureHEx, 0x140, 0x400, 4, 1};
    sdk::Observer observer{&events,
                           [](void* user, std::uint32_t, std::uint32_t n) noexcept {
                               static_cast<Events*>(user)->texture = n;
                           },
                           [](void* user, const sdk::Draw& d) noexcept {
                               auto& e = *static_cast<Events*>(user);
                               ++e.draws;
                               e.last = d;
                           }};
    {
        sdk::Observe outer(observer);
        sdk::observe_texture(0x120, 7);
        std::thread([&] { sdk::observe_draw(draw); }).join();
        {
            sdk::Observe mute({});
            sdk::observe_draw(draw);
        }
        set_enabled(false);
        sdk::observe_draw(draw);
        set_enabled(true);
    }
    sdk::observe_draw(draw);
    CHECK(events.texture == 7u);
    CHECK(events.draws == 1u);
    CHECK(events.last.vertices == 0x400u);
    CHECK(events.last.caller_return == 0x140u);
}
TEST_CASE(
    "A graphics observer sees the original request order across translated and native paths") {
    struct Events {
        std::array<sdk::GraphicsRequest, 8> commands{};
        unsigned size = 0, legacy = 0;
    } e;
    sdk::Observer sink{};
    sink.user = &e;
    sink.texture = [](void* p, std::uint32_t, std::uint32_t) noexcept {
        ++static_cast<Events*>(p)->legacy;
    };
    sink.draw = [](void* p, const sdk::Draw&) noexcept { ++static_cast<Events*>(p)->legacy; };
    sink.graphics = [](void* p, const sdk::GraphicsRequest& request) noexcept {
        auto& trace = *static_cast<Events*>(p);
        trace.commands.at(trace.size++) = request;
    };
    CHECK_FALSE(sdk::observing_graphics());
    {
        sdk::Observe trace(sink);
        CHECK(sdk::observing_graphics());
        sdk::observe_graphics(sdk::Upload{1, 2, 3, 128});
        sdk::observe_graphics(sdk::Texture{2, 42});
        sdk::observe_graphics(sdk::Palette{3, 5});
        sdk::observe_graphics(sdk::RenderState{4, 1, 2});
        sdk::observe_graphics(sdk::Begin{5, 1, sdk::DrawFormat::TextureEx});
        sdk::observe_draw({sdk::DrawFormat::TextureEx, 6, 0x0c000000, 4, 1});
        sdk::observe_graphics(sdk::Draw{sdk::DrawFormat::TextureEx, 7, 0x0c000080, 3, 1});
        {
            sdk::Observe mute({});
            CHECK_FALSE(sdk::observing_graphics());
            sdk::observe_texture(0, 99);
        }
        sdk::observe_graphics(sdk::End{8});
    }
    CHECK_FALSE(sdk::observing_graphics());
    REQUIRE(e.size == 8);
    CHECK(e.legacy == 3);
    for (unsigned i = 0; i < e.size; ++i)
        CHECK(std::visit([](const auto& op) { return op.caller_return; }, e.commands[i]) == i + 1);
    CHECK(std::get<sdk::Texture>(e.commands[1]).number == 42);
    CHECK(std::get<sdk::Draw>(e.commands[6]).count == 3);
}

TEST_CASE("SDK vertex inspection is bounded to a complete strip in one guest RAM mirror") {
    dream::mem::DcMemory mem;
    const auto source = 0x0c004000u;
    for (auto i = 0u; i < 14; ++i) mem.write32(source + 4 * i, 0x7fc00000u + i);
    sdk::Draw d{sdk::DrawFormat::TextureHEx, 0, 0x8d004000, 2, 0};
    sdk::Vertex v{};
    REQUIRE(sdk::read_vertex(mem, d, 1, v));
    CHECK(v.x == 0x7fc00007u);
    CHECK(v.u == 0x7fc0000au);
    CHECK(v.color == 0x7fc0000cu);
    CHECK(v.offset_color == 0x7fc0000du);
    d.format = sdk::DrawFormat::TextureEx;
    REQUIRE(sdk::read_vertex(mem, d, 1, v));
    CHECK(v.x == 0x7fc00006u);
    CHECK(v.color == 0x7fc0000bu);
    CHECK(v.offset_color == 0u);
    d.format = sdk::DrawFormat::Polygon;
    REQUIRE(sdk::read_vertex(mem, d, 1, v));
    CHECK(v.x == 0x7fc00004u);
    CHECK(v.u == 0u);
    CHECK(v.v == 0u);
    CHECK(v.color == 0x7fc00007u);
    CHECK_FALSE(sdk::read_vertex(mem, d, 2, v));
    for (auto addr : {source + 1, 0x0cfffff0u, 0xa05f9000u}) {
        d.vertices = addr;
        CHECK_FALSE(sdk::read_vertex(mem, d, 0, v));
    }
    d.vertices = source;
    d.count = 0x10000001u;
    CHECK_FALSE(sdk::read_vertex(mem, d, 0, v));
    CHECK(v.x == 0x7fc00004u);
}
}  // namespace
