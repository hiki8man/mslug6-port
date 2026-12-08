// See sink.h.
#include "dream/audio/sink.h"

#include <algorithm>

#include <SDL3/SDL.h>

namespace dream::audio {

Sink::~Sink() {
    close();
}

bool Sink::open(unsigned rate) {
    close();
    rate_ = rate;
    underflow_requests_ = 0;
    // SDL_Init is safe to call again when the window has already initialised the video subsystem;
    // each subsystem is counted separately.
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        error_ = std::string("SDL_InitSubSystem(audio): ") + SDL_GetError();
        return false;
    }
    audio_initialized_ = true;
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = static_cast<int>(rate);
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream_) {
        error_ = std::string("SDL_OpenAudioDeviceStream: ") + SDL_GetError();
        close();
        return false;
    }
    // A device opened this way starts paused, so that an application can queue something before
    // the first sample is due.
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
        error_ = std::string("SDL_ResumeAudioStreamDevice: ") + SDL_GetError();
        close();
        return false;
    }
    block_.reserve(kBlockFrames * 2);
    rate_ratio_ = 1.0f;
    return true;
}

void Sink::close() {
    if (stream_) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
    if (audio_initialized_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audio_initialized_ = false;
    }
    block_.clear();
}

unsigned Sink::queued_samples() const {
    if (!stream_)
        return 0;
    const int bytes = SDL_GetAudioStreamQueued(stream_);
    if (bytes <= 0)
        return 0;
    return static_cast<unsigned>(bytes) / 4u;  // 16-bit stereo
}

void Sink::monitor_underflow(bool enable) {
    if (!stream_)
        return;
    if (enable) {
        SDL_SetAudioStreamGetCallback(
            stream_, [](void* data, SDL_AudioStream*, int additional, int) {
                if (additional > 0)
                    static_cast<Sink*>(data)->underflow_requests_.fetch_add(1);
            }, this);
    } else {
        SDL_SetAudioStreamGetCallback(stream_, nullptr, nullptr);
    }
}

void Sink::push(std::int16_t left, std::int16_t right) {
    if (!stream_)
        return;
    block_.push_back(left);
    block_.push_back(right);
    ++pushed;
    if (block_.size() < kBlockFrames * 2)
        return;
    const unsigned queued = queued_samples();
    // Hard safety cap (e.g. unthrottled mode or OS pause): drop the block so latency cannot grow
    // without bound.
    if (queued > high_water) {
        dropped += kBlockFrames;
        block_.clear();
        return;
    }
    // Dynamic Rate Control via SDL3's built-in resampler: keep the playback queue near a low
    // target (~46 ms at 44.1 kHz) by nudging the stream frequency ratio within +/-0.5%, absorbing
    // the small clock mismatch between the SH-4 virtual 44.1 kHz tick and the host audio device
    // without dropping blocks or causing audible pitch shifts.
    const unsigned target = std::min(2048u, std::max(512u, high_water / 2u));
    const float err =
        std::clamp((static_cast<float>(queued) - static_cast<float>(target)) /
                       static_cast<float>(target),
                   -1.0f, 1.0f);
    constexpr float kMaxSkew = 0.005f;
    const float wanted = 1.0f + err * kMaxSkew;
    rate_ratio_ = rate_ratio_ * 0.85f + wanted * 0.15f;
    SDL_SetAudioStreamFrequencyRatio(stream_, rate_ratio_);
    flush();
}

void Sink::flush() {
    if (!stream_ || block_.empty())
        return;
    SDL_PutAudioStreamData(stream_, block_.data(),
                           static_cast<int>(block_.size() * sizeof(std::int16_t)));
    ++blocks;
    block_.clear();
}

}  // namespace dream::audio
