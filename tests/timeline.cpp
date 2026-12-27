#include "ps2/iop_event_queue.hpp"

struct Event {
    std::uint64_t at, seq;
    bool dma;
    bool hardware() const { return dma; }
};

int main() {
    ps2::iop::EventQueue<Event> events;
    events.push({11, 0, false});
    events.push({12, 1, true});
    events.push({12, 2, false});
    events.push({12, 3, true});
    events.push({14, 4, true});
    bool enabled = false;
    std::uint64_t now = 11;
    std::vector<std::uint64_t> seen;
    auto drain = [&] {
        events.consume_through(now, [&] { return enabled; }, [&](Event e) {
            seen.push_back(e.seq);
            if (e.seq == 1) {
                enabled = true;
                events.push({12, 5, false});
            }
            if (e.seq == 5) now = 14;
        });
    };
    drain();
    if (!seen.empty()) return 1;
    now = 12;
    drain();
    return seen == std::vector<std::uint64_t>{1, 0, 2, 3, 5, 4} && !events.next() ? 0 : 2;
}
