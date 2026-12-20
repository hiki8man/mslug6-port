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

// One call handles a whole Gekko event batch. Speculation is always undone
// before control returns to the network pump, even on the final iteration.
class Driver {
public:
    Driver(Machine&, UploadProbe, Observer);
    void process(GekkoGameEvent* const* events, int count);
    int frame() const { return history_.current().frame; }
    unsigned previews() const { return previews_; }
    unsigned reused() const { return reused_; }
    const History& history() const { return history_; }
    void confirm(int frame);
    void lockstep(bool enable) { lockstep_ = enable; }
    void abandon();
    void boundary(GekkoSession& session);

private:
    Machine& machine_;
    History history_;
    Observer observe_;
    int confirmed_ = -1;
    bool lockstep_ = false;
    bool allow_reuse_ = true;
    unsigned reused_ = 0;
    unsigned previews_ = 0;
};

struct Parameters {
    unsigned delay[2]{};
    unsigned runahead = 0;
    unsigned effective_ra() const;
};
GekkoConfig session_config();

}  // namespace dream::netplay
