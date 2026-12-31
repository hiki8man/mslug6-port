#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/mem/write_watch.h"

namespace dream::netplay {

enum class FingerprintMode;

// Owned by one history. The simulation thread is the sole caller and keeps
// the active banks stable until compute returns, including during replay.
class StateFingerprint {
public:
    explicit StateFingerprint(FingerprintMode);
    ~StateFingerprint();

    std::uint64_t compute(std::span<const mem::WriteWatch::Range, 3> banks,
                          std::span<const Checkpoint::Image> pages) const;

private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
};

}  // namespace dream::netplay
