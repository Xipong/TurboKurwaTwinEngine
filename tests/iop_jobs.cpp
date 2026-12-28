#include "iop/kernel_events.hpp"

using namespace ps2::iop::kernel;
using ps2::state::Reader;
using ps2::state::Writer;

// The same saved ordinal names different operations in the two layouts.
constexpr JobKind split[] = {kJobNone, kJobAlarm, kJobDmaDone, kJobCount};
constexpr JobKind ordered[] = {kJobNone, kJobDmaDone, kJobAlarm};

JobHandler handlers[kJobCount]{};
void complete(const Job &) {}

int main() {
    handlers[kJobNone] = handlers[kJobAlarm] = handlers[kJobDmaDone] = complete;
    for (bool flat : {false, true}) {
        const std::span<const JobKind> ids = flat ? std::span<const JobKind>(ordered) : std::span<const JobKind>(split);
        ScheduledJobs pending;
        pending.push({77, 3, {kJobAlarm, 9}});
        pending.push({77, 4, {kJobDmaDone, 10}});
        Writer checkpoint;
        pending.state(checkpoint, ids, flat, handlers);
        if (!pending.next() || pending.next()->seq != 3) return 1;

        // Verify bytes independently of the reader. A flat stream is ordered
        // by insertion for equal deadlines. A split stream starts with DMA.
        Writer wire;
        auto event = [&](std::uint64_t seq, std::uint32_t kind, std::uint32_t value) {
            std::uint64_t at = 77;
            Job job{kind, value};
            wire.fields(at, seq, job);
        };
        if (flat) {
            wire.count(2);
            event(3, 2, 9);
            event(4, 1, 10);
        } else {
            wire.count(1);
            event(4, 2, 10);
            wire.count(1);
            event(3, 1, 9);
        }
        if (checkpoint.out != wire.out) return 2;
        Reader reader(wire.out.data(), wire.out.size());
        ScheduledJobs restored;
        restored.state(reader, ids, flat, handlers);
        reader.require_end();
        if (!restored.next(false) || restored.pop(false).job.kind != kJobDmaDone) return 3;
        if (restored.next(false) || !restored.next() || restored.pop().job.kind != kJobAlarm) return 4;
        if (restored.next()) return 5;

        // Neither a reserved slot nor an out-of-range ordinal may dispatch.
        wire.out.clear();
        wire.count(1);
        event(3, 3, 9);
        if (!flat) wire.count(0);
        Reader bad(wire.out.data(), wire.out.size());
        try {
            restored.state(bad, ids, flat, handlers);
            return 6;
        } catch (const std::runtime_error &) {}
    }
    return 0;
}
