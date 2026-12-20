#pragma once
#include <memory>

#include "dream/runtime/audio_levels.h"

namespace dream::aica {
class Aica;
}
namespace dream::netplay {
class Playback {
public:
    explicit Playback(unsigned volume);
    ~Playback();
    // Local controls are read by the output mixer, including during network waits.
    void set_levels(AudioLevels levels);
    void attach(aica::Aica&);
    void begin(int frame);
    void tick();
    void end(const AudioSources& sources);
    void confirm(int frame);
    void check() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace dream::netplay
