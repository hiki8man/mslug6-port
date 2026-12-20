#pragma once
#include <memory>
namespace dream::aica {
class Aica;
}
namespace dream::netplay {
class Playback {
public:
    explicit Playback(unsigned volume);
    ~Playback();
    void attach(aica::Aica&);
    void begin(int frame);
    void tick();
    void end();
    void confirm(int frame);
    void check() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace dream::netplay
