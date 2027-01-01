#pragma once

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace ps2::ee {

inline constexpr std::int64_t kMaxSlice = 20000;

// Both the window and the EE can request shutdown. Publish exactly one
// immutable explanation before any observer can see the stop flag.
class HaltSignal {
    std::mutex writes_;
    std::string reason_;
    std::atomic<bool> pending_{false};
public:
    bool request(const std::string &reason) {
        const std::lock_guard lock(writes_);
        if (pending()) return false;
        reason_ = reason;
        pending_.store(true, std::memory_order_release);
        return true;
    }
    bool pending() const { return pending_.load(std::memory_order_acquire); }
    const std::string &reason() const {
        static const std::string empty;
        return pending() ? reason_ : empty;
    }
};

// An ordinary end of execution is not a request to cancel device work.
// A VU job checks the shutdown flag even before its first instruction.
// Publish its final packets and the selected picture before setting it.
inline void finish_frame(std::uint64_t frame, std::uint64_t limit, bool replay_complete,
                         const auto &outputs, auto stop) {
    if (!replay_complete && (!limit || frame < limit)) return;
    if constexpr (requires { outputs.publish_tail(); }) outputs.publish_tail();
    stop(replay_complete ? "the replay is over" : "frame limit reached");
}

struct Event {
    int id;
    std::uint64_t at;
    std::function<void()> action;
};

class Events {
    // Running removes a prefix in guest order. Keep the remaining interval in
    // place: in particular a callback may reschedule or cancel its successor.
    std::vector<Event> events_;
    std::size_t first_{};
    auto begin() const { return events_.begin() + first_; }
    auto begin() { return events_.begin() + first_; }
    void compact() {
        if (first_) { events_.erase(events_.begin(), begin()); first_ = 0; }
    }
public:
    void clear() { events_.clear(); first_ = 0; }
    void cancel(int id) {
        events_.erase(std::remove_if(begin(), events_.end(), [id](const Event &e) { return e.id == id; }), events_.end());
        if (first_ == events_.size()) clear();
    }
    void schedule(int id, std::uint64_t at, std::function<void()> action) {
        auto same = [id](const Event &e) { return e.id == id; };
        auto old = std::find_if(begin(), events_.end(), same);
        if (old != events_.end() && std::find_if(old + 1, events_.end(), same) != events_.end()) {
            cancel(id); // Old, noncanonical states can contain duplicate IDs.
            old = events_.end();
        }
        if (events_.empty()) {
            events_.push_back({id, at, std::move(action)});
            return;
        }
        // A replacement joins the end of its tick, including inside a callback.
        auto pos = events_.back().at <= at ? events_.end() :
                   std::ranges::upper_bound(begin(), events_.end(), at, {}, &Event::at);
        if (old != events_.end()) {
            // The replaced event already supplies one slot. Only the interval
            // between its old rank and its new rank changes.
            if (old < pos) { std::move(old + 1, pos, old); --pos; }
            else if (pos < old) std::move_backward(pos, old, old + 1);
            *pos = Event{id, at, std::move(action)};
            return;
        }
        // Insert from the opposite end when an expired slot is available.
        if (first_ && pos - begin() <= events_.end() - pos) {
            std::move(begin(), pos, begin() - 1);
            --first_;
            *(pos - 1) = Event{id, at, std::move(action)};
        } else {
            const auto offset = pos - begin();
            // Reclaim dead storage before growing; each compacted live
            // element is charged to at least one previously consumed event.
            if (events_.size() == events_.capacity() && first_ >= events_.size() - first_) compact();
            events_.insert(begin() + offset, Event{id, at, std::move(action)});
        }
    }
    std::uint64_t next() const { return events_.empty() ? UINT64_MAX : begin()->at; }
    std::uint64_t scheduled_at(int id) const {
        for (auto it = begin(); it != events_.end(); ++it) if (it->id == id) return it->at;
        return UINT64_MAX;
    }
    std::uint64_t run_due(auto clock) {
        while (!events_.empty() && begin()->at <= clock()) {
            auto action = std::exchange(begin()->action, {});
            if (++first_ == events_.size()) clear();
            action();
        }
        return next();
    }
    void state(auto &stream, auto restore) {
        compact(); // Only live events belong to the unchanged chronological wire format.
        stream.vec(events_, [&](Event &e) {
            stream.pod(e.id);
            stream.pod(e.at);
            if (stream.loading()) e.action = restore(e.id, e.at);
        });
        if (stream.loading()) std::ranges::stable_sort(events_, {}, &Event::at);
    }
};

inline constexpr std::int64_t slice_cycles(std::uint64_t now, std::uint64_t next) {
    if (next == UINT64_MAX) return kMaxSlice;
    if (next <= now) return 1;
    return static_cast<std::int64_t>(std::min<std::uint64_t>(next - now, kMaxSlice));
}

// A parked thread still owns its runnable slot. Unlike a dispatch refill,
// it owes no instruction cycle when an event is already due.
inline constexpr std::uint64_t parked_until(std::uint64_t now, std::uint64_t next, std::int32_t budget) {
    if (next <= now) return now;
    const auto slice = budget > 0 ? std::min<std::int64_t>(budget, kMaxSlice) : kMaxSlice;
    return now + std::min<std::uint64_t>(next - now, slice);
}

} // namespace ps2::ee
