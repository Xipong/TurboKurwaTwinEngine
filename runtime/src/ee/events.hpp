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
    std::vector<Event> events_;
public:
    void clear() { events_.clear(); }
    void cancel(int id) {
        std::erase_if(events_, [id](const Event &e) { return e.id == id; });
    }
    void schedule(int id, std::uint64_t at, std::function<void()> action) {
        cancel(id);
        // A replacement joins the end of its tick, including inside a callback.
        auto pos = std::ranges::upper_bound(events_, at, {}, &Event::at);
        events_.insert(pos, Event{id, at, std::move(action)});
    }
    std::uint64_t next() const { return events_.empty() ? UINT64_MAX : events_.front().at; }
    std::uint64_t scheduled_at(int id) const {
        for (const Event &e : events_) if (e.id == id) return e.at;
        return UINT64_MAX;
    }
    std::uint64_t run_due(auto clock) {
        while (!events_.empty() && events_.front().at <= clock()) {
            auto action = std::move(events_.front().action);
            events_.erase(events_.begin());
            action();
        }
        return next();
    }
    void state(auto &stream, auto restore) {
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
