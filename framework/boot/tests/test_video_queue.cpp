#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <utility>

#include "dream/runtime/pvr/core.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#include "machine/input_tape.h"
#include "patches/patch.h"
#include "video/video_queue.h"

namespace {
using namespace dream::boot;
using Status = VideoQueue::TakeStatus;

TEST_CASE("video: each save, load and notice keeps the slot selected when posted") {
    VideoQueue queue;
    CHECK_FALSE(queue.slot_requested());
    CHECK_FALSE(queue.request_slot(SlotRequest::Save, 0));
    CHECK_FALSE(queue.request_slot(SlotRequest::Load, 10));
    CHECK(queue.request_slot(SlotRequest::Save, 9));
    CHECK_FALSE(queue.request_slot(SlotRequest::Load, 1));
    CHECK(queue.slot_requested());
    CHECK(queue.pending_slot() == SlotRequest::Save);
    auto save = queue.take_slot_request();
    CHECK(save.kind == SlotRequest::Save);
    CHECK(save.number == 9);
    CHECK(queue.request_slot(SlotRequest::Load, 1));
    CHECK(queue.pending_slot() == SlotRequest::Load);
    queue.slot_notice(SlotNotice::Saving, save.number);
    const auto load = queue.take_slot_request();
    CHECK(load.kind == SlotRequest::Load);
    CHECK(load.number == 1);
    CHECK_FALSE(queue.slot_requested());
    const auto notice = queue.take_slot_notice();
    CHECK(notice.kind == SlotNotice::Saving);
    CHECK(notice.number == 9);
    CHECK(queue.take_slot_notice().kind == SlotNotice::None);
}

VideoRender draw(std::uint32_t address, std::uint64_t frame) {
    VideoRender job;
    job.address = address;
    job.state.frame = frame;
    return job;
}

VideoState display(std::uint64_t frame) {
    VideoState state;
    state.frame = frame;
    return state;
}

void check_draw(VideoQueue& queue, std::uint32_t address, std::uint64_t frame) {
    VideoWork job;
    REQUIRE(queue.take_or_timeout(job, 0) == Status::Work);
    const auto* render = std::get_if<VideoRender>(&job);
    REQUIRE(render != nullptr);
    CHECK(render->address == address);
    CHECK(render->state.frame == frame);
}

TEST_CASE("video: immediate presentation keeps the latest target without crossing a barrier") {
    VideoQueue queue;
    auto sync = draw(1, 2);
    sync.done = std::make_shared<std::promise<bool>>();
    REQUIRE(queue.enqueue(draw(0, 1)));
    REQUIRE(queue.enqueue(std::move(sync)));
    REQUIRE(queue.enqueue(draw(0, 3)));
    REQUIRE(queue.enqueue(draw(1, 4)));
    REQUIRE(queue.enqueue(draw(2, 5), VideoQueue::DrawPolicy::Latest));
    CHECK(queue.skipped_renders == 2);
    check_draw(queue, 0, 1);
    check_draw(queue, 1, 2);
    check_draw(queue, 2, 5);
    VideoWork job;
    CHECK(queue.take_or_timeout(job, 0) == Status::Timeout);
}

TEST_CASE("video: the newest scan-out keeps its place ahead of later draws") {
    VideoQueue queue;
    REQUIRE(queue.enqueue(draw(0, 1)));
    REQUIRE(queue.enqueue(draw(1, 1)));
    REQUIRE(queue.enqueue(draw(0, 2)));
    CHECK(queue.skipped_renders == 1);

    queue.scan_out(display(2));
    REQUIRE(queue.enqueue(draw(0, 3)));
    CHECK(queue.skipped_renders == 1);
    queue.scan_out(display(3));
    CHECK(queue.skipped_renders == 2);
    CHECK(queue.skipped_presents == 1);

    check_draw(queue, 1, 1);
    VideoWork job;
    REQUIRE(queue.take_or_timeout(job, 0) == Status::Work);
    REQUIRE(std::holds_alternative<VideoState>(job));
    CHECK(std::get<VideoState>(job).frame == 3);
    check_draw(queue, 0, 3);
    CHECK(queue.take_or_timeout(job, 0) == Status::Timeout);
}

TEST_CASE("video: coalescing does not cross synchronous writeback") {
    VideoQueue queue;
    REQUIRE(queue.enqueue(draw(1, 1)));
    auto sync = draw(1, 2);
    auto done = std::make_shared<std::promise<bool>>();
    sync.done = done;
    REQUIRE(queue.enqueue(std::move(sync)));
    REQUIRE(queue.enqueue(draw(1, 3)));
    queue.scan_out(display(3));
    queue.scan_out(display(4));
    CHECK(queue.skipped_renders == 0);

    check_draw(queue, 1, 1);
    VideoWork job;
    REQUIRE(queue.take_or_timeout(job, 0) == Status::Work);
    REQUIRE(std::holds_alternative<VideoRender>(job));
    CHECK(std::get<VideoRender>(job).done == done);
    check_draw(queue, 1, 3);
}

TEST_CASE("video: overload drops the oldest asynchronous draw and preserves writeback") {
    VideoQueue queue;
    auto sync = draw(0, 0);
    sync.done = std::make_shared<std::promise<bool>>();
    REQUIRE(queue.enqueue(std::move(sync)));
    constexpr auto last = static_cast<std::uint32_t>(kRenderTargetCount + 1);
    for (std::uint32_t i = 1; i <= last; ++i) REQUIRE(queue.enqueue(draw(i, i)));

    CHECK(queue.skipped_renders == 1);
    check_draw(queue, 0, 0);
    for (std::uint32_t i = 2; i <= last; ++i) check_draw(queue, i, i);
}

TEST_CASE("video: polling an empty queue does not sleep for a timer tick") {
    VideoQueue queue;
    VideoWork job;
    // Time a batch so a preemption cannot turn a microsecond check into a flaky test.
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 128; ++i) {
        REQUIRE(queue.take_or_timeout(job, 0) == Status::Timeout);
        REQUIRE(queue.take_or_timeout(job, -1) == Status::Timeout);
    }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100));
}

TEST_CASE("video: close rejects new submissions and drains or discards pending work") {
    VideoQueue queue;
    VideoWork job;
    CHECK(queue.take_or_timeout(job, 0) == Status::Timeout);
    REQUIRE(queue.enqueue(draw(0, 1)));
    SUBCASE("drain") {
        queue.close();
        REQUIRE(queue.take_or_timeout(job, 0) == Status::Work);
        CHECK(std::holds_alternative<VideoRender>(job));
    }
    SUBCASE("discard") {
        queue.close(true);
    }
    CHECK_FALSE(queue.enqueue(draw(0, 2)));
    queue.scan_out(display(2));
    CHECK(queue.take_or_timeout(job, 0) == Status::Closed);
    CHECK_FALSE(queue.take(job));
}

TEST_CASE("input: scripted buttons keep precedence over Maple rows without losing axes") {
    using namespace dream::maple;
    InputTape tape;
    InputTape::Pad pad{}, replay{};
    pad.buttons ^= kStart;
    replay.buttons ^= kA;
    replay.joy_y = 15;
    const InputTape::Row rows[]{{4, replay}};
    tape.at_read.push_back(true);
    std::size_t cursor = 0;
    tape.begin(4, rows, cursor, pad);
    tape.read(rows, cursor, pad, true);
    CHECK(cursor == 1);
    CHECK(pad.buttons == (0xffff ^ kStart));
    CHECK(pad.joy_y == 15);
}

TEST_CASE("input: old frame rows latch at Out, Maple rows consume one list each") {
    using namespace dream::maple;
    InputTape tape;
    ControllerState p, a, b;
    a.buttons ^= kA;
    b.buttons ^= kB;
    const InputTape::Row rows[]{{11, a}, {11, b}, {11, a}, {11, p}, {13, b}};
    tape.at_read = {false, false, true, true, false};
    std::size_t next = 0;
    tape.begin(11, rows, next, p);
    CHECK(p.buttons == b.buttons);
    CHECK(next == 2);
    tape.read(rows, next, p);
    CHECK(p.buttons == a.buttons);
    const auto cursor = next;
    tape.read(rows, next, p);
    CHECK(p.buttons == 0xffff);
    next = cursor;
    p = a;
    tape.read(rows, next, p);
    CHECK(p.buttons == 0xffff);
    tape.read(rows, next, p);
    CHECK(next == 4);
    tape.begin(12, rows, next, p);
    CHECK(next == 4);
    tape.begin(13, rows, next, p);
    CHECK(p.buttons == b.buttons);
}

TEST_CASE("input: no phantom list at Out, unchanged first list preserves second change and coin") {
    using namespace dream::maple;
    InputTape tape;
    std::vector<InputTape::Row> rows;
    const auto append = [&](std::uint64_t f, ControllerState p, bool list) {
        rows.emplace_back(f, p);
        tape.at_read.push_back(list);
    };
    std::size_t cursor = 0;
    std::uint64_t count = 0;
    ControllerState last, pad;
    tape.begin(41, {}, cursor, pad);
    tape.coin = true;
    tape.record(pad, false, last, count, append);
    tape.begin(42, {}, cursor, pad);
    tape.record(pad, false, last, count, append);
    tape.record(pad, true, last, count, append);
    CHECK(rows.size() == 1);
    pad.buttons ^= kA;
    tape.record(pad, true, last, count, append);
    CHECK((pad.buttons & kD) != 0);
    tape.begin(43, {}, cursor, pad);
    tape.coin = false;
    tape.record(pad, false, last, count, append);
    REQUIRE(rows.size() == 4);
    ControllerState played;
    tape.begin(41, rows, cursor, played);
    CHECK(played.buttons == (0xffff ^ kD));
    tape.begin(42, rows, cursor, played);
    tape.read(rows, cursor, played);
    CHECK(played.buttons == (0xffff ^ kD));
    tape.read(rows, cursor, played);
    CHECK(played.buttons == (0xffff ^ kD ^ kA));
    tape.begin(43, rows, cursor, played);
    CHECK(played.buttons == pad.buttons);
}

TEST_CASE("video: guest samples only the latest switch positions on both panels") {
    using namespace dream::maple;
    VideoQueue queue;
    ControllerState one, two;
    one.buttons ^= kLeft | kA | kStart;
    two.buttons ^= kRight | kB;
    queue.publish_input(one, one, true, true);
    queue.publish_input(two, {}, false, false);
    queue.publish_input({}, two, false, true);

    ControllerState p2;
    bool coin1 = false, coin2 = false;
    auto p1 = queue.read_input(p2, coin1, coin2);
    CHECK(p1.buttons == ControllerState{}.buttons);
    CHECK(p2.buttons == two.buttons);
    CHECK_FALSE(coin1);
    CHECK(coin2);

    p1 = queue.read_input(p2, coin1, coin2);
    CHECK(p1.buttons == ControllerState{}.buttons);
    CHECK(p2.buttons == two.buttons);
    CHECK_FALSE(coin1);
    CHECK(coin2);

    queue.publish_input({}, {}, false, false);
    queue.read_input(p2, coin1, coin2);
    CHECK(p2.buttons == ControllerState{}.buttons);
    CHECK_FALSE(coin2);
}

TEST_CASE("video: readback queues behind earlier draws without blocking the guest snapshot") {
    VideoQueue queue;
    REQUIRE(queue.enqueue(draw(0, 10)));
    auto saved = queue.begin_save_frame();
    REQUIRE(saved.valid());
    VideoWork job;
    const auto first = queue.take_or_timeout(job, 2000);
    CHECK(first == Status::Work);
    CHECK(std::holds_alternative<VideoRender>(job));
    const auto next = queue.take_or_timeout(job, 2000);
    REQUIRE(next == Status::Work);
    auto* barrier = std::get_if<VideoSlotJob>(&job);
    REQUIRE(barrier);
    CHECK(barrier->request == SlotRequest::Save);
    CHECK(saved.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout);
    SUBCASE("completed") {
        const auto replacement = SlotFrame{}.encode({});
        barrier->done.set_value(replacement);
        CHECK(saved.get() == replacement);
    }
    SUBCASE("readback failed") {
        barrier->done.set_value({});
        CHECK_FALSE(saved.get());
    }
    SUBCASE("abandoned by the consumer") {
        job = VideoState{};
        CHECK_THROWS_AS(saved.get(), std::future_error);
    }
    queue.close(true);
    CHECK_FALSE(queue.begin_save_frame().valid());
    CHECK_FALSE(queue.reset_for_load(SlotFrame{}.encode({})));
}

TEST_CASE("video: a disk frame retains all RGBA pixels and scanout metadata") {
    SlotFrame source;
    source.frame = (std::uint64_t{1} << 39) + 123;
    source.valid = true;
    source.offscreen = true;
    source.shown.enabled = true;
    source.shown.width = 2;
    source.shown.height = 2;
    source.shown.address = 0x1234;
    source.shown.modulus = 24;
    source.shown.format = dream::render::FramebufferFormat::Argb8888;
    source.shown.concat = 5;
    const std::vector<std::uint32_t> original{0xabcdef01, 0xff345678, 0x00000000, 0xffffffaa};
    const auto image = source.encode(original);
    REQUIRE(image);
    SlotFrame restored;
    std::vector<std::uint32_t> pixels;
    REQUIRE(restored.decode(*image, &pixels));
    CHECK(pixels == original);
    CHECK(restored.valid);
    CHECK(restored.offscreen);
    CHECK(restored.frame == source.frame);
    CHECK(restored.shown.enabled);
    CHECK_FALSE(restored.shown.blanked);
    CHECK(restored.shown.width == 2);
    CHECK(restored.shown.height == 2);
    CHECK(restored.shown.address == source.shown.address);
    CHECK(restored.shown.modulus == source.shown.modulus);
    CHECK(restored.shown.format == source.shown.format);
    CHECK(restored.shown.concat == source.shown.concat);

    SlotBytes broken = *image;
    REQUIRE(broken.size() >= 24);
    SUBCASE("short header") {
        broken.erase(broken.begin() + 1, broken.end());
    }
    SUBCASE("short payload") {
        broken.pop_back();
    }
    SUBCASE("unexpected trailing data") {
        broken.push_back(1);
    }
    SUBCASE("invalid dimensions") {
        std::fill_n(broken.begin() + 16, 8, 0xff);
    }
    SUBCASE("invalid flags") {
        broken[4] = 0xff;
    }
    restored.frame = 99;
    CHECK_FALSE(restored.decode(broken, &pixels));
    CHECK(restored.frame == 99);
    CHECK(pixels == original);
}

TEST_CASE("video: disabled and blanked scanouts carry no stale pixels") {
    SlotFrame source;
    SUBCASE("no scanout yet") {}
    SUBCASE("blanked") {
        source.valid = true;
        source.shown.blanked = true;
    }
    const auto image = source.encode({});
    REQUIRE(image);
    SlotFrame restored;
    std::vector<std::uint32_t> pixels{1, 2, 3};
    REQUIRE(restored.decode(*image, &pixels));
    CHECK(restored.valid == source.valid);
    CHECK(restored.shown.blanked == source.shown.blanked);
    CHECK(pixels.empty());
}

TEST_CASE("video: a malformed disk image cannot discard pending scanout") {
    VideoQueue queue;
    queue.scan_out(display(33));
    CHECK_FALSE(queue.reset_for_load({}));
    auto restored = std::async(std::launch::async, [&] {
        return queue.reset_for_load(std::make_shared<SlotBytes>(1, 0));
    });
    const auto status = restored.wait_for(std::chrono::seconds(2));
    if (status != std::future_status::ready)
        queue.close(true);
    REQUIRE(status == std::future_status::ready);
    CHECK_FALSE(restored.get());
    VideoWork work;
    REQUIRE(queue.take_or_timeout(work, 0) == Status::Work);
    CHECK(std::get<VideoState>(work).frame == 33);
}

TEST_CASE("video: restoring clears held buttons and coins only after acknowledgement") {
    using namespace dream::maple;
    VideoQueue queue;
    ControllerState input;
    input.buttons ^= kA;
    queue.publish_input(input, input, true, true);
    queue.requests = VideoQueue::Screenshot | VideoQueue::Capture | VideoQueue::ToggleFps;
    const auto image = SlotFrame{}.encode({});
    bool success = true;
    SUBCASE("restore succeeds") {}
    SUBCASE("restore fails") {
        success = false;
    }
    auto restored = std::async(std::launch::async, [&] { return queue.reset_for_load(image); });
    VideoWork job;
    const auto status = queue.take_or_timeout(job, 2000);
    if (status != Status::Work)
        queue.close(true);
    REQUIRE(status == Status::Work);
    auto& barrier = std::get<VideoSlotJob>(job);
    CHECK(barrier.request == SlotRequest::Load);
    CHECK(barrier.image == image);
    barrier.done.set_value(success ? image : SlotData{});
    CHECK(restored.get() == success);
    ControllerState p2;
    bool coin1 = false, coin2 = false;
    const auto p1 = queue.read_input(p2, coin1, coin2);
    CHECK(p1.buttons == (success ? ControllerState{}.buttons : input.buttons));
    CHECK(p2.buttons == p1.buttons);
    CHECK(coin1 == !success);
    CHECK(coin2 == !success);
    CHECK((queue.requests.load() == VideoQueue::ToggleFps) == success);
}

TEST_CASE("video: snapshots own TA data and skip background patches for render-to-texture") {
    struct Background : Patch {
        Background() : Patch({"test", "", "", dream::MenuOption::toggle(true)}) {}
        bool configure(int, const PatchOptions&) override { return true; }
        std::optional<std::uint32_t> capture_render_background(dream::System& sys) const override {
            return static_cast<std::uint32_t>(sys.ctx.cycles);
        }
    };
    const PatchFactory factories[] = {
        []() -> std::unique_ptr<Patch> { return std::make_unique<Background>(); }};
    Patches patches(factories);
    dream::System sys;
    VideoSnapshots snapshots;
    constexpr auto target = dream::pvr::Core::kFbWSof1 / 4;
    decltype(VideoState::regs) regs{};
    std::array<std::uint32_t, 8> commands{};
    sys.ctx.cycles = 1234;
    regs[target] = 0x1000;
    commands[0] = 0x80000000;
    const auto screen = snapshots.draw(sys, regs.data(), commands, patches);
    sys.ctx.cycles += 10;
    regs[target] = 0x01002000;
    commands[0] = 0;
    const auto rtt = snapshots.draw(sys, regs.data(), commands, patches);
    REQUIRE(screen.stream.size() == commands.size());
    CHECK(screen.stream.front() == 0x80000000);
    CHECK(screen.state.regs[target] == 0x1000);
    CHECK(screen.state.guest_cycles == 1234);
    CHECK(screen.state.frame == sys.spg.frames());
    REQUIRE(screen.background_patches.size() == 1);
    CHECK(screen.background_patches.front().state == 1234);
    CHECK(rtt.address == 0x2000);
    CHECK(rtt.background_patches.empty());
    CHECK(rtt.state.pages == screen.state.pages);
}

TEST_CASE("video: borrowed texture versions belong only to the matching screen submission") {
    using Core = dream::pvr::Core;
    dream::System sys;
    Core core(sys.sched, sys.holly, sys.spg, sys.memory);
    Patches patches(std::span<const PatchFactory>{});
    VideoSnapshots snapshots;
    VideoRender job;
    constexpr auto edge = kVideoPagesPerChunk * kVideoPageSize;
    sys.memory.write8(0x04000000u + edge, 42);
    const auto original = snapshots.capture(sys.memory);
    std::array<std::uint8_t, 4> bytes{7, 8, 9, 10};
    const Core::TextureRange ranges[]{{edge - 1, bytes}, {0x1000, bytes, true}};
    bool screen = false;
    core.texture_handoff = [&](std::uint32_t isp, bool saved, bool value) -> Core::TextureRanges {
        CHECK(isp == 0);
        CHECK_FALSE(saved);
        screen = value;
        return ranges;
    };
    core.on_render = [&](const auto& words) {
        CHECK(Core::screen_textures(nullptr).empty());
        job = snapshots.draw(sys, core.reg_block(), words, patches);
    };
    core.write(Core::kRegBase + Core::kStartRender, 1, 4);
    CHECK(screen);
    CHECK(Core::screen_textures(core.reg_block()).empty());
    CHECK(job.state.regs[0x1000 / 4] == 0x0a090807);
    CHECK(core.reg(0x1000) == 0);
    bytes.fill(0);
    const auto& pages = *job.state.pages;
    CHECK((*pages[kVideoPagesPerChunk - 1]).back() == 7);
    CHECK((*pages[kVideoPagesPerChunk]).front() == 8);
    CHECK(pages[0] == (*original)[0]);
    CHECK(snapshots.capture(sys.memory) == original);
    CHECK((*(*original)[kVideoPagesPerChunk]).front() == 42);
    core.write(Core::kRegBase + Core::kFbWSof1, 0x01000000u, 4);
    core.write(Core::kRegBase + Core::kStartRender, 1, 4);
    CHECK_FALSE(screen);
    CHECK(job.state.pages == original);
    CHECK(job.state.regs[0x1000 / 4] == 0);
}

TEST_CASE("video: VRAM snapshots share clean pages and preserve previous frame contents") {
    dream::mem::DcMemory memory;
    VideoSnapshots snapshots;
    constexpr std::uint32_t base = 0x04000000;
    constexpr std::uint32_t page = 64;  // first bit in the second dirty bitmap word
    constexpr std::uint32_t address = base + page * kVideoPageSize;
    memory.write8(address, 0x12);
    const auto first = snapshots.capture(memory);
    REQUIRE(first != nullptr);
    REQUIRE((*first)[page] != nullptr);
    CHECK(snapshots.capture(memory) == first);

    memory.write8(address, 0x34);
    const auto next = snapshots.capture(memory);
    REQUIRE(next != nullptr);
    REQUIRE((*next)[page] != nullptr);
    CHECK((*first)[page] != (*next)[page]);
    CHECK((*first)[page - 1] == (*next)[page - 1]);
    CHECK((*first)[page + 1] == (*next)[page + 1]);
    CHECK((*(*first)[page])[0] == 0x12);
    CHECK((*(*next)[page])[0] == 0x34);
    CHECK(snapshots.capture(memory) == next);
}

TEST_CASE("video: taking one machine's snapshot cannot consume another's dirty pages") {
    dream::mem::DcMemory a, b;
    VideoSnapshots first, second;
    const auto old_a = first.capture(a);
    const auto old_b = second.capture(b);
    a.write8(0x04000000u, 1);
    b.write8(0x04000000u + kVideoPageSize, 2);
    const auto new_a = first.capture(a);
    const auto new_b = second.capture(b);
    CHECK((*new_a)[1] == (*old_a)[1]);
    CHECK((*new_b)[0] == (*old_b)[0]);
    CHECK((*(*new_a)[0])[0] == 1);
    CHECK((*(*new_b)[1])[0] == 2);
}

}  // namespace
