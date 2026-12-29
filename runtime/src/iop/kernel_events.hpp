#pragma once
#include "kernel.hpp"
#include "ps2/iop_event_queue.hpp"
#include "ps2/state_stream.hpp"

#include <algorithm>
#include <stdexcept>

namespace ps2::iop::kernel {

struct Event {
    std::uint64_t at;
    std::uint64_t seq;
    Job job;
    bool hardware() const { return job.kind == kJobSpuTick || job.kind == kJobDmaDone; }
};

// Hardware must remain runnable even if a soft job is masked on restore.
// Store each heap in place, including the original insertion sequence.
class ScheduledJobs : public EventQueue<Event> {
public:
    void state(ps2::state::Stream &s, const JobHandler (&handlers)[kJobCount]) {
        for (Heap *heap : {&hardware_, &software_}) {
            s.vec(*heap, [&](Event &event) {
                s.fields(event.at, event.seq, event.job);
                if (event.job.kind >= kJobCount || !handlers[event.job.kind])
                    throw std::runtime_error("invalid scheduled IOP job");
                if (&heap_for(event) != heap)
                    throw std::runtime_error("invalid scheduled IOP queue");
            });
            if (s.loading() && !std::is_heap(heap->begin(), heap->end(), Later{}))
                throw std::runtime_error("invalid IOP event order");
        }
    }
};

} // namespace ps2::iop::kernel
