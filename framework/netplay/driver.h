#pragma once

#include "netplay/machine.h"
#include <gekkonet.h>

namespace dream::netplay {

struct Step {
    int frame;
    Inputs keys;
    Output output;
    bool replay;
};
using Observer = std::function<void(const Step&)>;

// Only confirmed barriers advance the gate. Speculative markers can disappear
// on replay and therefore never change the prediction mode on their own.
class LoadGate {
public:
    bool accepts(Load marker) const;
    void confirm(Load marker);
    bool loading() const { return loading_; }
    bool predicts_inputs() const { return !loading_ && predict_after_; }

private:
    bool loading_ = false;
    bool predict_after_ = true;
};

// One call handles a whole Gekko event batch. Speculation is always undone
// before control returns to the network pump, even on the final iteration.
class Driver {
public:
    Driver(Machine&, UploadProbe, Observer);
    void process(GekkoGameEvent* const* events, int count);
    int frame() const { return history_.current().frame; }
    unsigned previews() const { return previews_; }
    unsigned reused() const { return reused_; }
    void log_replays() const;
    // Keep the attempted step intact when an exception unwinds the guest.
    const char* phase() const { return phase_; }
    int attempted() const { return attempted_; }
    int rewind_depth() const { return depth_; }
    const History& history() const { return history_; }
    void confirm(int frame);
    void lockstep(bool enable) { lockstep_ = enable; }
    void abandon();
    void boundary(GekkoSession& session);

private:
    friend class MatchTrace;
    void note_output(const Output& out);
    std::uint64_t batch_hash_ = 0;
    Machine& machine_;
    History history_;
    Observer observe_;
    int confirmed_ = -1;
    const char* phase_ = "network";
    int attempted_ = -1, depth_ = 0;
    bool lockstep_ = false;
    bool allow_reuse_ = true;
    unsigned reused_ = 0;
    unsigned previews_ = 0;
    // Host diagnostics only. Never stored in a checkpoint or exchanged with a peer.
    unsigned corrections_ = 0, late_ = 0;
    std::int64_t total_ns_ = 0, peak_ns_ = 0;
};

struct Parameters {
    unsigned delay[2]{};
    unsigned runahead = 0;
    unsigned effective_ra() const;
};
GekkoConfig session_config();

}  // namespace dream::netplay
