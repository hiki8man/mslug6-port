#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "dream/runtime/checkpoint.h"

namespace dream::mem {
class DcMemory;
}

namespace dream::netplay {

// Local handles only. A handle from an abandoned timeline must never select
// a replacement checkpoint with the same frame number.
struct Ticket {
    std::uint64_t serial;
    std::int32_t frame;
    std::uint32_t reserved = 0;
    bool operator==(const Ticket&) const = default;
};

struct Upload {
    std::uint32_t ram_offset;
    std::uint32_t length;
};
using UploadProbe = std::function<std::optional<Upload>(std::uint32_t vram_offset)>;

class History {
public:
    static constexpr int depth = 6;
    explicit History(mem::DcMemory&, UploadProbe = {});
    ~History();

    Ticket reset(int frame, Checkpoint::Image devices);
    void trim();
    Ticket current() const;
    void begin();
    Ticket commit(Checkpoint::Image devices);
    // One before-image can span an entire runahead sequence or an aborted step.
    Checkpoint::Image discard();
    Checkpoint::Image rewind(Ticket target);
    std::size_t references() const;
    std::size_t retained_bytes() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dream::netplay
