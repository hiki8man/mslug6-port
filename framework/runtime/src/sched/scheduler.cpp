#include "dream/runtime/sched/scheduler.h"

#include <utility>

#include "dream/runtime/checkpoint.h"

namespace dream::sched {

void Scheduler::capture(Checkpoint& slot) {
    // IDs are append-only. Preserve exact absolute deadlines and the installed callbacks, even
    // when a later registration has moved the vector since capture.
    // Registration order distinguishes devices with the same name (e.g. G2 channels).
    slot.require(slot.count(events_.size(), 4096) == events_.size());
    std::vector<std::uint64_t> deadlines;
    deadlines.reserve(events_.size());
    for (const auto& event : events_) {
        slot.require(slot.count(event.name.size(), 4096) == event.name.size());
        for (char c : event.name) slot.require(slot.value(c) == c);
        deadlines.push_back(slot.value(event.deadline));
    }
    slot.keep(now_);
    slot.on_restore([this, deadlines = std::move(deadlines)] {
        head_ = kNone;
        for (std::size_t i = 0; i < events_.size(); ++i) {
            auto& event = events_[i];
            event.deadline = i < deadlines.size() ? deadlines[i] : kNever;
            event.next = kNone;
            if (event.deadline != kNever)
                insert(static_cast<int>(i));
        }
    });
}

int Scheduler::add(std::string name, Callback cb) {
    events_.push_back(Event{std::move(name), std::move(cb), kNever});
    return static_cast<int>(events_.size() - 1);
}

void Scheduler::insert(int id) noexcept {
    auto& e = events_[static_cast<std::size_t>(id)];
    int* link = &head_;
    while (*link != kNone) {
        auto& other = events_[static_cast<std::size_t>(*link)];
        // Equal deadlines run in registration order, even after a zero-delay rearm.
        if (other.deadline > e.deadline || (other.deadline == e.deadline && *link > id))
            break;
        link = &other.next;
    }
    e.next = *link;
    *link = id;
}

void Scheduler::request(int id, std::uint64_t cycles) {
    auto& e = events_[static_cast<std::size_t>(id)];
    const auto deadline = cycles == kNever ? kNever : now_ + cycles;
    if (deadline == e.deadline)
        return;
    if (e.deadline != kNever) {
        int* link = &head_;
        while (*link != id) link = &events_[static_cast<std::size_t>(*link)].next;
        *link = e.next;
        e.next = kNone;
    }
    e.deadline = deadline;
    if (deadline != kNever)
        insert(id);
}

std::uint64_t Scheduler::next_deadline() const noexcept {
    return head_ == kNone ? kNever : events_[static_cast<std::size_t>(head_)].deadline;
}

void Scheduler::advance_to(std::uint64_t target) {
    while (head_ != kNone) {
        auto& event = events_[static_cast<std::size_t>(head_)];
        const auto best = event.deadline;
        if (best > target)
            break;
        const std::uint64_t late = now_ > best ? now_ - best : 0;
        if (now_ < best)
            now_ = best;
        // Unlink first. The callback may re-arm, cancel another event or advance again.
        head_ = event.next;
        event.next = kNone;
        event.deadline = kNever;
        event.cb(now_, late);
    }
    if (target > now_)
        now_ = target;
}

}  // namespace dream::sched
