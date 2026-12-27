#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace ps2::iop {

// Hardware (SPU/DMA) keeps running under CpuSuspendIntr. Each provider owns
// its event payload, interrupt policy, and checkpoint representation. The
// order of equal deadlines is the original insertion sequence across queues.
template<class Event>
class EventQueue {
protected:
    using Heap = std::vector<Event>;
    Heap hardware_, software_;

    struct Later {
        bool operator()(const Event &a, const Event &b) const {
            return a.at != b.at ? a.at > b.at : a.seq > b.seq;
        }
    };

    Heap &heap_for(const Event &event) { return event.hardware() ? hardware_ : software_; }

private:
    bool software_first(bool enabled) const {
        return enabled && !software_.empty() &&
               (hardware_.empty() || Later{}(hardware_.front(), software_.front()));
    }

public:
    void push(Event event) {
        auto &heap = heap_for(event);
        heap.push_back(std::move(event));
        std::push_heap(heap.begin(), heap.end(), Later{});
    }

    const Event *next(bool software_enabled = true) const {
        const auto &heap = software_first(software_enabled) ? software_ : hardware_;
        return heap.empty() ? nullptr : &heap.front();
    }

    Event pop(bool software_enabled = true) {
        auto &heap = software_first(software_enabled) ? software_ : hardware_;
        std::pop_heap(heap.begin(), heap.end(), Later{});
        Event event = std::move(heap.back());
        heap.pop_back();
        return event;
    }

    // Remove before dispatch. A callback can reenter, schedule another job
    // for this tick, or change which events may be delivered.
    void consume_through(const std::uint64_t &now, auto enabled, auto dispatch) {
        for (;;) {
            const bool software = enabled();
            const auto *event = next(software);
            if (!event || event->at > now) return;
            dispatch(pop(software));
        }
    }

    void clear() {
        hardware_.clear();
        software_.clear();
    }
};

} // namespace ps2::iop
