#include <chrono>
#include <future>
#include <utility>

#include "boot/video/video_queue.h"
#include "doctest.h"

namespace {
using namespace dream::boot;
using Status = VideoQueue::TakeStatus;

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

TEST_CASE("video: close rejects new submissions and drains or discards pending work") {
    VideoQueue queue;
    VideoWork job;
    CHECK(queue.take_or_timeout(job, 0) == Status::Timeout);
    REQUIRE(queue.enqueue(draw(0, 1)));
    SUBCASE("drain") {
        queue.close();
        REQUIRE(queue.take(job));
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

TEST_CASE("video: short input pulses survive one poll, independently for each player") {
    using namespace dream::maple;
    VideoQueue queue;
    ControllerState one, two;
    one.buttons ^= kA;
    two.buttons ^= kB;
    queue.publish_input(one, two, true, false);
    queue.publish_input({}, two, false, true);

    ControllerState p2;
    bool coin1 = false, coin2 = false;
    auto p1 = queue.read_input(p2, coin1, coin2);
    CHECK(p1.buttons == one.buttons);
    CHECK(p2.buttons == two.buttons);
    CHECK(coin1);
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

TEST_CASE("video: saving waits for earlier draws and a discarded barrier releases the producer") {
    VideoQueue queue;
    REQUIRE(queue.enqueue(draw(0, 10)));
    auto saved = std::async(std::launch::async, [&] { return queue.save_frame(); });
    VideoWork job;
    const auto first = queue.take_or_timeout(job, 2000);
    CHECK(first == Status::Work);
    CHECK(std::holds_alternative<VideoRender>(job));
    const auto next = queue.take_or_timeout(job, 2000);
    if (next != Status::Work)
        queue.close(true);
    REQUIRE(next == Status::Work);
    auto* barrier = std::get_if<VideoSlotJob>(&job);
    if (!barrier)
        queue.close(true);
    REQUIRE(barrier);
    CHECK(barrier->request == SlotRequest::Save);
    CHECK(saved.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout);
    SUBCASE("completed") {
        barrier->done.set_value(true);
        CHECK(saved.get());
    }
    SUBCASE("abandoned by the consumer") {
        job = VideoState{};
        CHECK_FALSE(saved.get());
    }
    queue.close(true);
    CHECK_FALSE(queue.save_frame());
    CHECK_FALSE(queue.reset_for_load());
}

TEST_CASE("video: restoring drops old controller and coin pulses only after acknowledgement") {
    using namespace dream::maple;
    VideoQueue queue;
    ControllerState input;
    input.buttons ^= kA;
    queue.publish_input(input, input, true, true);
    queue.publish_input({}, {}, false, false);
    queue.requests = VideoQueue::Screenshot | VideoQueue::Capture | VideoQueue::ToggleFps;
    auto restored = std::async(std::launch::async, [&] { return queue.reset_for_load(); });
    VideoWork job;
    const auto status = queue.take_or_timeout(job, 2000);
    if (status != Status::Work)
        queue.close(true);
    REQUIRE(status == Status::Work);
    auto& barrier = std::get<VideoSlotJob>(job);
    CHECK(barrier.request == SlotRequest::Load);
    bool success = false;
    SUBCASE("restore succeeds") {
        success = true;
    }
    SUBCASE("restore fails") {
        success = false;
    }
    barrier.done.set_value(success);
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
}  // namespace
