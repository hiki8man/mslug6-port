#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "dream/runtime/checkpoint.h"

#include "netplay/adapter.h"

namespace dream::mem {
class DcMemory;
}

namespace dream::netplay {

// Positive buttons, plus a separate coin wire per cabinet seat.
using Inputs = std::array<std::uint32_t, 2>;
constexpr std::uint32_t coin = 1u << 16;
struct Output {
    std::uint64_t ta = 0, pcm = 0;
    std::uint32_t draws = 0, samples = 0;
    Load load = Load::None;
    bool operator==(const Output&) const = default;
};

// Local metadata, stored with the exact device pages that produced it.
// A plain checkpoint has no eligible controller fields.
struct StepInfo {
    Inputs keys{};
    Output output{};
    std::array<bool, 2> unread{};
    std::array<std::size_t, 2> buttons{};
};
struct ReusedStep {
    Checkpoint::Image devices;
    Output output;
};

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

// Local scheduling only. Both modes produce identical wire values.
enum class FingerprintMode { Auto, Serial };

class History {
public:
    static constexpr int depth = 6;
    explicit History(mem::DcMemory&, UploadProbe = {}, FingerprintMode = FingerprintMode::Auto);
    ~History();

    Ticket reset(int frame, Checkpoint::Image devices);
    void trim();
    Ticket current() const;
    // File diagnostics name a frame, never a live process ticket.
    Ticket ticket_for_replay(int frame) const;
    // The active branch only. Read the live banks and saved device pages in place.
    std::uint64_t fingerprint() const;
    void begin();
    Ticket commit(Checkpoint::Image devices, const StepInfo& step = {});
    // One before-image can span an entire runahead sequence or an aborted step.
    Checkpoint::Image discard();
    Checkpoint::Image rewind(Ticket target);
    // On success rewind to the corrected child. A miss leaves history untouched.
    std::optional<ReusedStep> reuse(Ticket parent, Inputs corrected);
    // Only used when abandoning the active session. Never accept a peer handle.
    Checkpoint::Image abandon_after(int confirmed);
    std::size_t references() const;
    std::size_t retained_bytes() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dream::netplay
