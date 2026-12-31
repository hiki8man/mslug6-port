#include "netplay/window_video.h"

#include <cstring>

#include "doctest.h"
#include "video/ninja_batch.h"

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

TEST_CASE("LAN RA0 through RA3 publish the last draw even when the final VBlank is idle") {
    for (int interval : {1, 2}) {
        for (int ra = 0; ra <= 3; ++ra) {
            CAPTURE(interval);
            CAPTURE(ra);
            VideoTest t;
            int previous = -1;
            for (int real = 100; real < 118; ++real) {
                CAPTURE(real);
                for (int step = real; step <= real + ra; ++step) {
                    const bool preview = step != real;
                    if (step % interval == 0)
                        t.stage(step, preview, static_cast<unsigned>(step));
                    else
                        t.video.begin(step, preview);
                    t.video.vblank(static_cast<std::uint64_t>(step), 0);
                }
                t.video.publish(ra != 0, t.queue);
                // With draws every other VBlank, RA3 must show 102, 104, 104, 106, ...
                // The repeated image still uses the real scan-out clock.
                const int last = (real + ra) / interval * interval;
                REQUIRE(t.queue.take_or_timeout(t.work, 0) == VideoQueue::TakeStatus::Work);
                if (last == previous) {
                    const auto& held = std::get<boot::VideoState>(t.work);
                    CHECK(held.regs[0x050 / 4] == static_cast<unsigned>(last));
                    CHECK(held.frame == static_cast<std::uint64_t>(real));
                } else {
                    const auto& draw = std::get<VideoRender>(t.work);
                    CHECK(draw.address == static_cast<unsigned>(last));
                    CHECK(draw.state.frame == static_cast<std::uint64_t>(real));
                }
                CHECK(t.queue.take_or_timeout(t.work, 0) == VideoQueue::TakeStatus::Timeout);
                previous = last;
            }
        }
    }
}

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

#ifdef DREAM_NINJA_LIVE
TEST_CASE_FIXTURE(VideoTest,
                  "LAN commands follow the published picture across preview and rewind") {
    const auto put = [&](int frame, bool preview) {
        video.begin(frame, preview);
        VideoRender job;
        job.ninja = std::make_shared<boot::NinjaBatch>();
        std::weak_ptr<const boot::NinjaBatch> owner = job.ninja;
        video.stage(std::move(job));
        return owner;
    };
    const auto original = put(4, false);
    const auto speculative = put(5, true);
    video.publish(true, queue);
    CHECK(original.expired());
    CHECK_FALSE(speculative.expired());
    REQUIRE(queue.take_or_timeout(work, 0) == VideoQueue::TakeStatus::Work);
    CHECK(std::get<VideoRender>(work).ninja.get() == speculative.lock().get());
    const auto corrected = put(5, false);
    const auto future = put(6, true);
    video.begin(5, false);
    CHECK(corrected.expired());
    CHECK(future.expired());
    CHECK_FALSE(speculative.expired());
    work = boot::VideoState{};
    CHECK(speculative.expired());
}
#endif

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

TEST_CASE_FIXTURE(VideoTest, "LAN video recycles overwritten and unused stream buffers") {
    video.begin(1, false);
    VideoRender first;
    first.address = 10;
    first.stream.reserve(128);
    first.stream.assign(64, 1u);
    const auto* real_ptr = first.stream.data();
    video.stage(std::move(first));

    // Re-staging the same branch reuses the overwritten vector's allocation.
    video.begin(2, false);
    auto reused = video.take_stream();
    CHECK(reused.data() == real_ptr);
    CHECK(reused.capacity() >= 128);
    reused.assign(64, 2u);
    VideoRender second;
    second.address = 20;
    second.stream = std::move(reused);
    video.stage(std::move(second));

    // Publishing the preview leaves the real slot's buffer in the spare pool.
    video.begin(3, true);
    VideoRender spec;
    spec.address = 30;
    spec.stream.assign(32, 3u);
    video.stage(std::move(spec));
    video.publish(true, queue);
    expect(30);

    video.begin(3, false);
    auto recycled = video.take_stream();
    CHECK(recycled.data() == real_ptr);
    CHECK(recycled.capacity() >= 128);
}

}  // namespace
}  // namespace dream::netplay
