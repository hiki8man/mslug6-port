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
