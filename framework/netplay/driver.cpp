#include "netplay/driver.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "dream/runtime/system.h"

namespace dream::netplay {

unsigned Parameters::effective_ra() const {
    if (delay[0] > 8 || delay[1] > 8 || runahead > 3)
        throw std::invalid_argument("invalid input delay or runahead");
    return std::min({delay[0], delay[1], runahead});
}
GekkoConfig session_config() {
    GekkoConfig config{};
    config.num_players = 2;
    config.input_size = sizeof(Inputs::value_type);
    config.state_size = sizeof(Ticket);
    config.max_input_prediction_window = History::depth;
    return config;
}

Driver::Driver(Machine& machine, UploadProbe probe, Observer observer)
    : machine_(machine),
      history_(machine.system().memory, std::move(probe)),
      observe_(std::move(observer)) {
    history_.reset(-1, machine_.capture());
}
void Driver::confirm(int f) {
    if (f < confirmed_ || f > frame())
        throw std::logic_error("invalid confirmation frontier");
    confirmed_ = f;
}

void Driver::boundary(GekkoSession& session) {
    if (confirmed_ != frame() || !gekko_commit_history_boundary(&session, confirmed_))
        throw std::logic_error("cannot commit unconfirmed history boundary");
    // Keep the current handle valid: a prediction may need to load this exact frame.
    history_.trim();
}

void Driver::process(GekkoGameEvent* const* events, int count) {
    bool preview = false;
    int ahead = 0;
    for (int i = 0; i < count; ++i) {
        const auto& event = *events[i];
        switch (event.type) {
            case GekkoSaveEvent: {
                const auto& save = event.data.save;
                if (save.frame != frame() || save.portable || preview)
                    throw std::logic_error("unexpected save event");
                const auto id = history_.current();
                std::memcpy(save.state, &id, sizeof(id));
                *save.state_len = sizeof(id);
                *save.checksum = 0;  // Local handles are never peer checksums.
                if (save.speculative) {
                    history_.begin();
                    preview = true;
                }
                break;
            }
            case GekkoLoadEvent: {
                const auto& load = event.data.load;
                Ticket id{};
                if (preview || load.state_len != sizeof(id) || load.frame < confirmed_)
                    throw std::logic_error("invalid rollback request");
                std::memcpy(&id, load.state, sizeof(id));
                if (id.frame != load.frame)
                    throw std::logic_error("incorrect rollback frame");
                if (load.speculative) {
                    if (id != history_.current())
                        throw std::logic_error("stale runahead state");
                } else {
                    machine_.restore(history_.rewind(id));
                }
                break;
            }
            case GekkoAdvanceEvent: {
                const auto& adv = event.data.adv;
                Inputs keys{};
                if (adv.input_len != sizeof(keys) || adv.speculative != preview ||
                    adv.frame != frame() + 1 + ahead)
                    throw std::logic_error("misaligned Gekko inputs");
                std::memcpy(keys.data(), adv.inputs, sizeof(keys));
                if (preview) {
                    if (++ahead > 3)
                        throw std::logic_error("runahead limit exceeded");
                    machine_.advance(adv.frame, keys);
                    ++previews_;
                } else {
                    history_.begin();
                    const auto output = machine_.advance(adv.frame, keys);
                    history_.commit(machine_.capture());
                    if (observe_)
                        observe_({adv.frame, keys, output, adv.rolling_back});
                }
                break;
            }
            default:
                throw std::logic_error("unsupported Gekko event");
        }
    }
    if (preview)
        machine_.restore(history_.discard());
}

}  // namespace dream::netplay
