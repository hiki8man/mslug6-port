#include "netplay/window_video.h"

#include <cstring>

#include "doctest.h"

namespace dream::netplay {
namespace {
using boot::VideoQueue;
using boot::VideoRender;
using boot::VideoWork;

TEST_CASE("LAN snapshots preserve published VRAM through runahead and rewind") {
    mem::DcMemory memory;
    History history(memory);
    boot::VideoSnapshots snapshots;
    const auto image = std::make_shared<Checkpoint::Buffer>(1);
    const auto start = history.reset(-1, image);
    constexpr unsigned base = 0x04000000;
    constexpr unsigned page = boot::kVideoPageSize;
    const auto initial = snapshots.capture(memory);
    history.begin();
    memory.write8(base, 1);
    history.commit(image);
    const auto real = snapshots.capture(memory);
    history.begin();
    memory.write8(base + page, 2);
    const auto preview = snapshots.capture(memory);
    memory.write8(base + 2 * page, 3);
    history.discard();
    const auto resumed = snapshots.capture(memory);
    CHECK((*(*real)[0])[0] == 1);
    CHECK((*(*preview)[1])[0] == 2);
    CHECK((*(*resumed)[1])[0] == 0);
    CHECK((*real)[0] == (*resumed)[0]);
    CHECK((*real)[1] != (*resumed)[1]);
    history.rewind(start);
    const auto corrected = snapshots.capture(memory);
    CHECK((*(*real)[0])[0] == 1);
    CHECK((*(*corrected)[0])[0] == 0);
    CHECK((*initial)[3] == (*corrected)[3]);
    for (std::size_t i = 0; i < corrected->size(); ++i)
        REQUIRE(std::memcmp((*corrected)[i]->data(), memory.vram() + i * page, page) == 0);
}

struct VideoTest {
    WindowVideo video;
    VideoQueue queue;
    VideoWork work;

    void stage(int frame, bool preview, unsigned address) {
        video.begin(frame, preview);
        VideoRender job;
        job.address = address;
        video.stage(std::move(job));
    }

    void expect(unsigned address) {
        REQUIRE(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Work);
        CHECK(std::get<VideoRender>(work).address == address);
        CHECK(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Timeout);
    }
};

TEST_CASE_FIXTURE(VideoTest, "LAN presents held pictures at the real VBlank cadence") {
    constexpr std::uint64_t period = 3'333'333;
    stage(4, false, 10);
    video.vblank(100, period);
    stage(5, true, 20);
    video.vblank(101, 2 * period);
    video.publish(true, queue);
    REQUIRE(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Work);
    const auto& draw = std::get<VideoRender>(work);
    CHECK(draw.address == 20);
    CHECK(draw.state.frame == 100);
    CHECK(draw.state.guest_cycles == period);

    // Catching up to an unchanged speculative draw is still a real scan-out.
    stage(5, false, 20);
    video.vblank(101, 2 * period);
    video.publish(false, queue);
    REQUIRE(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Work);
    const auto& held = std::get<boot::VideoState>(work);
    CHECK(held.regs[0x050 / 4] == 20);
    CHECK(held.frame == 101);
    CHECK(held.guest_cycles == 2 * period);
    video.publish(false, queue);  // A load fence has no new clock tick.
    CHECK(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Timeout);

    // Replayed steps and speculative VBlanks do not run up the clock.
    video.begin(4, false);
    video.vblank(100, period);
    video.begin(5, false);
    video.vblank(101, 2 * period);
    video.begin(6, false);
    video.vblank(102, 3 * period);
    video.begin(7, true);
    video.vblank(103, 4 * period);
    video.publish(true, queue);
    REQUIRE(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Work);
    CHECK(std::get<boot::VideoState>(work).guest_cycles == 3 * period);
    CHECK(video.published == 3);
    CHECK(video.repeats == 2);
    CHECK(video.previews == 1);
}

TEST_CASE_FIXTURE(VideoTest, "LAN never presents a stale repeat ahead of a replacement draw") {
    video.begin(0, false);
    video.vblank(10, 100);
    video.publish(false, queue);
    CHECK(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Timeout);
    stage(1, false, 10);
    video.vblank(11, 200);
    video.publish(false, queue);
    video.begin(2, false);
    video.vblank(12, 300);
    video.publish(false, queue);
    stage(3, false, 20);
    video.vblank(13, 400);
    video.publish(false, queue);
    expect(20);
    CHECK(video.published == 3);
    CHECK(queue.skipped_presents == 1);
    CHECK(queue.skipped_renders == 1);
}

TEST_CASE_FIXTURE(VideoTest, "LAN video selects a preview once and replaces it after correction") {
    stage(4, false, 10);
    stage(5, true, 20);
    video.publish(true, queue);
    expect(20);
    stage(5, false, 20);
    video.publish(false, queue);
    CHECK(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Timeout);
    stage(5, false, 30);
    video.publish(false, queue);
    expect(30);
    CHECK(video.previews == 1);
}

TEST_CASE_FIXTURE(VideoTest, "LAN video replaces a preview when real inputs change without LOAD") {
    stage(8, true, 10);
    video.publish(true, queue);
    expect(10);
    video.begin(8, false, {4, 0});
    VideoRender corrected;
    corrected.address = 20;
    video.stage(std::move(corrected));
    video.publish(false, queue);
    expect(20);
}

TEST_CASE_FIXTURE(VideoTest, "LAN video drops a blocked preview and superseded corrections") {
    stage(4, false, 10);
    stage(5, true, 20);
    video.publish(false, queue);
    expect(10);
    stage(5, false, 30);
    stage(6, false, 40);
    video.begin(5, false);
    video.publish(false, queue);
    CHECK(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Timeout);
    stage(6, false, 50);
    video.begin(7, false);
    video.publish(true, queue);
    expect(50);
}

}  // namespace
}  // namespace dream::netplay
