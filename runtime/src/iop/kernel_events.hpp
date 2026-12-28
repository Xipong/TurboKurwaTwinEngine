#pragma once
#include "kernel.hpp"
#include "ps2/iop_event_queue.hpp"
#include "ps2/state_stream.hpp"

#include <algorithm>
#include <span>
#include <stdexcept>

namespace ps2::iop::kernel {

struct Event {
    std::uint64_t at;
    std::uint64_t seq;
    Job job;
    bool hardware() const { return job.kind == kJobSpuTick || job.kind == kJobDmaDone; }
};

// Job ordinals belong to the save format. Translation is confined to this
// boundary, so every device schedules and consumes the same in-memory jobs.
class ScheduledJobs : public EventQueue<Event> {
public:
    void state(ps2::state::Stream &s, std::span<const JobKind> ids, bool chronological,
               const JobHandler (&handlers)[kJobCount]) {
        auto transfer = [&](Event &event) {
            Job wire = event.job;
            if (s.saving()) {
                const auto id = std::find(ids.begin(), ids.end(), wire.kind);
                if (id == ids.end()) throw std::runtime_error("unrepresentable scheduled IOP job");
                wire.kind = static_cast<std::uint32_t>(id - ids.begin());
            }
            s.fields(event.at, event.seq, wire);
            if (s.loading()) {
                if (wire.kind >= ids.size() || ids[wire.kind] >= kJobCount || !handlers[ids[wire.kind]])
                    throw std::runtime_error("invalid scheduled IOP job");
                event.job = wire;
                event.job.kind = ids[wire.kind];
            }
        };
        if (chronological) {
            Heap events;
            if (s.saving()) {
                auto pending = *this;
                while (pending.next()) events.push_back(pending.pop());
            }
            s.vec(events, transfer);
            if (s.loading()) {
                clear();
                for (auto event : events) push(event);
            }
            return;
        }
        // Keep the actual heaps and tie breakers, including on rollback.
        for (Heap *heap : {&hardware_, &software_}) {
            s.vec(*heap, [&](Event &event) {
                transfer(event);
                if (s.loading() && &heap_for(event) != heap)
                    throw std::runtime_error("invalid scheduled IOP queue");
            });
            if (s.loading() && !std::is_heap(heap->begin(), heap->end(), Later{}))
                throw std::runtime_error("invalid IOP event order");
        }
    }
};

} // namespace ps2::iop::kernel
