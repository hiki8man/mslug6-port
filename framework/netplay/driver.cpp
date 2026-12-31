#include "netplay/driver.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

#include "dream/log.h"
#include "dream/runtime/pvr/draw_trace.h"
#include "dream/runtime/system.h"

namespace dream::netplay {

bool LoadGate::accepts(Load marker) const {
    if (loading_)
        return marker == Load::End;
    return marker == Load::Begin || marker == Load::BeginNoPrediction;
}

void LoadGate::confirm(Load marker) {
    if (!accepts(marker))
        throw std::logic_error("unexpected load barrier");
    loading_ = marker != Load::End;
    if (loading_)
        predict_after_ = marker == Load::Begin;
}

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
    const auto* disabled = std::getenv("DREAM_NETPLAY_DISABLE_REUSE");
    allow_reuse_ = !disabled || *disabled != '1';
    history_.reset(-1, machine_.capture());
}
void Driver::confirm(int f) {
    if (f < confirmed_ || f > frame())
        throw std::logic_error("invalid confirmation frontier");
    confirmed_ = f;
}

void Driver::abandon() {
    if (frame() != confirmed_)
        machine_.restore(history_.abandon_after(confirmed_));
}

void Driver::boundary(GekkoSession& session) {
    if (confirmed_ != frame() || !gekko_commit_history_boundary(&session, confirmed_))
        throw std::logic_error("cannot commit unconfirmed history boundary");
    // Keep the current handle valid: a prediction may need to load this exact frame.
    history_.trim();
}

void Driver::log_replays() const {
    DREAM_LOG_INFO(Rollback,
                   "Corrections=%u reused=%u previews=%u total_ms=%.3f max_ms=%.3f over_16.67ms=%u",
                   corrections_, reused_, previews_, static_cast<double>(total_ns_) / 1e6,
                   static_cast<double>(peak_ns_) / 1e6, late_);
}

void Driver::note_output(const Output& out) {
    for (const auto word : {out.ta, out.pcm, static_cast<std::uint64_t>(out.load),
                            (std::uint64_t(out.draws) << 32) | out.samples})
        batch_hash_ = (batch_hash_ ^ word) * 1099511628211ull;
}

void Driver::process(GekkoGameEvent* const* events, int count) {
    batch_hash_ = 0;
    // Time only the correction, from the real LOAD through the last replay
    // SAVE. Exclude the next forward step, local runahead and network waits.
    using Clock = std::chrono::steady_clock;
    static const bool profile = std::getenv("DREAM_NETPLAY_PROFILE") != nullptr;
    Clock::time_point started;
    int last = -1, depth = 0;
    unsigned reuse_before = 0;
    bool preview = false, blocked = false, forward = false;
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
                if (depth && save.frame == last && !save.speculative) {
                    const auto elapsed = Clock::now() - started;
                    const std::int64_t ns =
                        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
                    ++corrections_;
                    total_ns_ += ns;
                    peak_ns_ = std::max(peak_ns_, ns);
                    if (ns > 1'000'000'000 / 60)
                        ++late_;
                    if (profile)
                        std::fprintf(
                            stderr, "LAN replay end_frame=%d rb_steps=%d first_reused=%u ns=%lld\n",
                            last, depth, reused_ - reuse_before, static_cast<long long>(ns));
                    DREAM_LOG_DEBUG(Rollback, "Correction end_frame=%d steps=%d reused=%u ns=%lld",
                                    last, depth, reused_ - reuse_before,
                                    static_cast<long long>(ns));
                    depth = 0;
                }
                if (save.speculative) {
                    history_.begin();
#ifdef DREAM_NINJA_LIVE
                    if (auto* t = pvr::DrawTrace::current(); t && t->kamui())
                        t->event(pvr::DrawTrace::PreviewBegin);
#endif
                    preview = true;
                }
                break;
            }
            case GekkoLoadEvent: {
                const auto& load = event.data.load;
                phase_ = load.speculative ? "preview-base" : "restore";
                attempted_ = load.frame;
                depth_ = load.speculative ? 0 : frame() - load.frame;
                Ticket id{};
                if (preview || load.state_len != sizeof(id) || load.frame < confirmed_)
                    throw std::logic_error("invalid rollback request");
                std::memcpy(&id, load.state, sizeof(id));
                if (id.frame != load.frame)
                    throw std::logic_error("incorrect rollback frame");
                if (load.speculative) {
                    if (id != history_.current())
                        throw std::logic_error("stale runahead state");
                    break;
                }
                if (id.frame < frame() &&
                    (profile || log::enabled(log::Module::Rollback, log::Level::Info))) {
                    last = frame();
                    depth = last - id.frame;
                    reuse_before = reused_;
                    started = Clock::now();
                }
                // Only consume a paired rollback LOAD + first ADVANCE. The
                // following SAVE still publishes a fresh ticket to Gekko.
                if (allow_reuse_ && !lockstep_ && !blocked && id.frame < frame() && i + 1 < count &&
                    events[i + 1]->type == GekkoAdvanceEvent) {
                    const auto& next = events[i + 1]->data.adv;
                    if (next.rolling_back && !next.speculative && next.frame == id.frame + 1 &&
                        next.input_len == sizeof(Inputs)) {
                        Inputs keys{};
                        std::memcpy(keys.data(), next.inputs, sizeof(keys));
                        if (auto saved = history_.reuse(id, keys)) {
                            phase_ = "reuse";
                            attempted_ = next.frame;
                            machine_.restore_reused(next.frame, keys, *saved);
                            note_output(saved->output);
                            ++reused_;
                            ++i;
                            if (observe_)
                                observe_({next.frame, keys, saved->output, true});
                            break;
                        }
                    }
                }
                machine_.restore(history_.rewind(id));
                break;
            }
            case GekkoAdvanceEvent: {
                const auto& adv = event.data.adv;
                Inputs keys{};
                if (adv.input_len != sizeof(keys) || adv.speculative != preview ||
                    adv.frame != frame() + 1 + ahead)
                    throw std::logic_error("misaligned Gekko inputs");
                std::memcpy(keys.data(), adv.inputs, sizeof(keys));
                attempted_ = adv.frame;
                phase_ = preview            ? "preview"
                         : adv.rolling_back ? "replay"
                         : lockstep_        ? "loading"
                                            : "forward";
                if (!adv.rolling_back)
                    depth_ = 0;
                if (preview) {
                    if (++ahead > 3)
                        throw std::logic_error("runahead limit exceeded");
                    if (!blocked) {
                        // A later VBlank can hold the previous image. Let the sink keep the
                        // last actual draw until the whole preview is accepted or discarded.
                        const auto preview_output = machine_.advance(adv.frame, keys, true);
                        note_output(preview_output);
                        blocked = preview_output.load != Load::None;
                        ++previews_;
                    }
                } else {
                    if (lockstep_ && adv.rolling_back)
                        throw std::logic_error("rollback during synchronized load");
                    if (!lockstep_)
                        history_.begin();
                    // The corrected TA is still available if a later step holds
                    // this picture. Keep all save/restore callbacks outside.
                    const auto output = [&] {
#ifdef DREAM_NINJA_LIVE
                        const pvr::DrawTrace::ReplayScope pause(adv.rolling_back);
#endif
                        return machine_.advance(adv.frame, keys);
                    }();
                    note_output(output);
                    if (lockstep_)
                        history_.reset(adv.frame, machine_.capture());
                    else {
                        StepInfo info;
                        auto devices = machine_.capture(Checkpoint::Scope::Devices, &info);
                        history_.commit(std::move(devices), info);
                    }
                    blocked |= output.load != Load::None;
                    forward |= !adv.rolling_back;
                    if (observe_)
                        observe_({adv.frame, keys, output, adv.rolling_back});
                }
                break;
            }
            default:
                throw std::logic_error("unsupported Gekko event");
        }
    }
    if (preview) {
        phase_ = "discard-preview";
        machine_.restore(history_.discard());
#ifdef DREAM_NINJA_LIVE
        if (auto* t = pvr::DrawTrace::current(); t && t->kamui())
            t->event(pvr::DrawTrace::PreviewDiscard);
#endif
    }
    phase_ = "publish";
    // A held poll can replay several corrected frames. Publish only with
    // the next forward step or the explicit flush at a confirmed fence.
    if (forward && machine_.sink())
        machine_.sink()->publish(preview && !blocked);
    phase_ = "network";
    attempted_ = -1;
    depth_ = 0;
}

}  // namespace dream::netplay
