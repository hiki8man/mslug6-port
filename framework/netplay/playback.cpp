#include "netplay/playback.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "dream/audio/sink.h"
#include "dream/log.h"
#include "dream/runtime/aica/aica.h"
#include "dream/runtime/aica/write_listener.h"
#include "dream/runtime/checkpoint.h"

#include "netplay/history.h"
#include "netplay/playback_gap.h"

namespace dream::netplay {
namespace {
using namespace std::chrono_literals;
using Page = std::array<std::uint8_t, mem::DcMemory::kAudioPage>;
constexpr unsigned wave_size = mem::DcMemory::kAramSize;
using Waves = std::array<std::shared_ptr<const Page>, wave_size / sizeof(Page)>;

struct Command {
    unsigned sample, offset, value, size;
};
struct Packet {
    int frame = -1;
    unsigned length = 0;
    std::vector<Command> writes;
    Waves waves;
    AudioSources sources;
};

void apply(aica::Mixer& mixer, std::uint8_t* regs, const Command& w) {
    const auto offset = w.offset;
    if (offset >= 0x4000 && offset < 0x4580) {
        mixer.dsp_state_write(offset, w.value, w.size);
        return;
    }
    if (w.size == 1)
        regs[offset] = static_cast<std::uint8_t>(w.value);
    else {
        const auto value = static_cast<std::uint16_t>(w.value);
        std::memcpy(regs + (offset & ~1u), &value, sizeof(value));
    }
    if (offset < 0x2000)
        mixer.channel_reg_written(offset >> 7, offset & 127, w.size);
    else if ((offset & ~3u) == 0x2804)
        mixer.ring_buffer_written();
    else if (offset >= 0x3400 && offset < 0x3c00)
        mixer.dsp_program_written();
}
}  // namespace

struct Playback::Impl final : aica::WriteListener {
    // Producer. Unconfirmed packets are replaced on rewind. Every page has
    // an immutable owner so the audio thread never reads guest memory.
    aica::Aica* guest = nullptr;
    std::array<Packet, History::depth + 2> pending;
    Packet* collecting = nullptr;
    Waves latest{};
    int next = 0;
    std::uint64_t last_underflows = 0;
    std::mutex lock;
    std::deque<Packet> ready;
    AudioLevels levels{};
    std::atomic<bool> failed{false};
    // Consumer. The only state copied from the guest mixer is the initial
    // checkpoint. No rewind or extra host samples go back to the game.
    PlaybackGap::Registers regs{};
    std::vector<std::uint8_t> wave = std::vector<std::uint8_t>(wave_size);
    Waves playing{};
    aica::Mixer mixer{regs.data(), wave.data()};
    PlaybackGap gap{mixer, regs, wave.data()};
    unsigned gain;
    std::uint64_t extended = 0, commands = 0, audible = 0, played = 0;
    audio::Sink device;
    std::jthread worker;

    explicit Impl(unsigned volume) : gain(volume) {}
    void written(unsigned offset, unsigned value, unsigned size) override {
        // Ignore timer, interrupt and monitor traffic. Slot writes include
        // the original KYONEX bit before the guest mixer consumes it.
        if (offset < 0x2810 || (offset >= 0x3000 && offset < 0x4580))
            collecting->writes.push_back({collecting->length, offset, value, size});
    }
    void snapshot() {
        auto* src = guest->aram();
        const auto dirty = guest->take_audio_pages();
        for (std::size_t i = 0; i < latest.size(); ++i, src += sizeof(Page)) {
            auto& ref = latest[i];
            if (ref && !dirty[i])
                continue;
            if (!ref || std::memcmp(src, ref->data(), sizeof(Page))) {
                auto page = std::make_shared<Page>();
                std::memcpy(page->data(), src, sizeof(Page));
                ref = std::move(page);
            }
        }
    }
    void update(const Waves& waves) {
        for (size_t i = 0; i < waves.size(); ++i) {
            if (playing[i] == waves[i])
                continue;
            playing[i] = waves[i];
            std::memcpy(wave.data() + i * sizeof(Page), playing[i]->data(), sizeof(Page));
        }
    }
    void mix(unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            std::int16_t l = 0, r = 0;
            mixer.sample(l, r);
            gap.blend(l, r);
            const auto v = static_cast<int>(gain);
            l = static_cast<std::int16_t>(l * v / 100);
            r = static_cast<std::int16_t>(r * v / 100);
            if (l || r)
                ++audible;
            device.push(l, r);
        }
    }
    void play(std::stop_token stop) {
        bool started = false;
        AudioSources sources;
        while (!stop.stop_requested()) {
            const auto queued = device.queued_samples();
            if (queued >= 2304) {
                std::this_thread::sleep_for(1ms);
                continue;
            }
            Packet packet;
            AudioLevels local;
            {
                std::lock_guard guard(lock);
                local = levels;
                if (!ready.empty()) {
                    packet = std::move(ready.front());
                    ready.pop_front();
                }
            }
            if (packet.frame >= 0) {
                gap.resume();
                // Keep each confirmed frame's ADX and voice bank mapping
                // paired with its writes, even if the guest is already ahead.
                sources = packet.sources;
                mixer.set_output_levels(local, sources);
                unsigned pos = 0;
                for (auto& w : packet.writes) {
                    mix(w.sample - pos);
                    pos = w.sample;
                    apply(mixer, regs.data(), w);
                    ++commands;
                }
                mix(packet.length - pos);
                // These are end-of-step pages. ADX has already refilled
                // parts of its ring that were heard earlier in this step.
                // Install them only after consuming the previous contents.
                update(packet.waves);
                ++played;
            } else if (started && queued < 1024) {
                // Keep already-started channels running during a network gap.
                // No synthetic key-on, key-off, fade or time stretch.
                mixer.set_output_levels(local, sources);
                gap.extend([&] { mix(256); });
                extended += 256;
            } else {
                std::this_thread::sleep_for(1ms);
                continue;
            }
            device.flush();
            if (!started && device.queued_samples() >= 2048) {
                device.monitor_underflow(true);
                device.set_paused(false);
                started = true;
            }
        }
        device.monitor_underflow(false);
    }
};

Playback::Playback(unsigned volume) : impl_(std::make_unique<Impl>(volume)) {}
void Playback::set_levels(AudioLevels levels) {
    std::lock_guard guard(impl_->lock);
    impl_->levels = levels;
}
Playback::~Playback() {
    auto& p = *impl_;
    if (p.worker.joinable()) {
        p.worker.request_stop();
        p.worker.join();
        // Only after the mixer has stopped may we read its non-atomic counters.
        DREAM_LOG_INFO(Audio,
                       "Match confirmed=%d played=%llu extended_samples=%llu "
                       "underflows=%llu dropped=%llu",
                       p.next, p.played, p.extended, p.device.underflow_requests(), p.device.dropped);
        std::fprintf(stderr,
                     "AV volume=%u confirmed_audio=%d played=%llu writes=%llu audible=%llu "
                     "extended=%llu underflows=%llu dropped=%llu\n",
                     p.gain, p.next, p.played, p.commands, p.audible, p.extended,
                     p.device.underflow_requests(), p.device.dropped);
    }
}
void Playback::attach(aica::Aica& guest) {
    auto& p = *impl_;
    p.guest = &guest;
    for (unsigned i = 0; i < p.regs.size(); i += 2) {
        const auto v = static_cast<std::uint16_t>(guest.reg16(i));
        std::memcpy(p.regs.data() + i, &v, sizeof(v));
    }
    p.snapshot();
    p.update(p.latest);
    Checkpoint save;
    guest.mixer.capture(save);
    Checkpoint restore(save.image());
    p.mixer.capture(restore);
    restore.restore();
    if (!p.device.open()) {
        DREAM_LOG_ERROR(Audio, "Could not open match audio output");
        throw std::runtime_error(p.device.error());
    }
    p.device.set_paused(true);
    p.worker = std::jthread([&p](std::stop_token stop) {
        try {
            p.play(stop);
        } catch (...) {
            p.failed = true;
        }
    });
}
void Playback::begin(int frame) {
    auto& p = *impl_;
    auto& pending = p.pending[frame % p.pending.size()];
    if (frame < p.next || (pending.frame >= p.next && pending.frame != frame))
        throw std::logic_error("audio history exhausted");
    pending.frame = frame;
    pending.length = 0;
    pending.writes.clear();
    p.collecting = &pending;
    aica::WriteListener::current = &p;
}
void Playback::tick() {
    if (impl_->collecting)
        ++impl_->collecting->length;
}
void Playback::end(const AudioSources& sources) {
    auto& p = *impl_;
    aica::WriteListener::current = nullptr;
    if (!p.collecting)
        return;
    p.snapshot();
    p.collecting->waves = p.latest;
    p.collecting->sources = sources;
    p.collecting = nullptr;
}
void Playback::confirm(int frame) {
    auto& p = *impl_;
    auto& pending = p.pending[frame % p.pending.size()];
    if (frame != p.next || pending.frame != frame)
        throw std::logic_error("out-of-order confirmed audio");
    ++p.next;
    // Sample the callback's atomic counter on the simulation thread only.
    if (p.next % 60 == 0) {
        const auto count = p.device.underflow_requests();
        if (count != p.last_underflows) {
            DREAM_LOG_WARN(Audio, "Match underflows=%llu total=%llu confirmed=%d",
                           count - p.last_underflows, count, p.next);
            p.last_underflows = count;
        }
    }
    std::lock_guard guard(p.lock);
    if (p.ready.size() >= 32) {
        DREAM_LOG_ERROR(Audio, "Match playback stalled frame=%d", frame);
        throw std::runtime_error("audio playback stalled");
    }
    p.ready.push_back(std::move(pending));
}
void Playback::check() const {
    if (impl_->failed) {
        DREAM_LOG_ERROR(Audio, "Match audio worker failed");
        throw std::runtime_error("audio worker failed");
    }
}
}  // namespace dream::netplay
