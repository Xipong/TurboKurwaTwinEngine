#include "iop/kernel_events.hpp"

using namespace ps2::iop::kernel;
using ps2::state::Reader;
using ps2::state::Writer;

namespace {
JobHandler handlers[kJobCount]{};
void complete(const Job &) {}

void write_event(Writer &wire, std::uint64_t seq, Job job) {
    std::uint64_t at = 77;
    wire.fields(at, seq, job);
}

bool rejected(Writer &wire) {
    Reader reader(wire.out.data(), wire.out.size());
    ScheduledJobs restored;
    try {
        restored.state(reader, handlers);
        reader.require_end();
    } catch (const std::runtime_error &) { return true; }
    return false;
}
}

int main() {
    for (auto kind : {kJobNone, kJobAlarm, kJobDmaDone, kJobSifBindRetry, kJobDeleteThread})
        handlers[kind] = complete;
    ScheduledJobs pending;
    const Job alarm{kJobAlarm, 9}, dma{kJobDmaDone, 10};
    const Job retry{kJobSifBindRetry, 0x1234, 0x5678, 0, 0x76543210};
    const Job deletion{kJobDeleteThread, 7};
    pending.push({77, 3, alarm});
    pending.push({77, 4, dma});
    pending.push({77, 5, retry});
    pending.push({77, 6, deletion});
    Writer checkpoint;
    pending.state(checkpoint, handlers);
    if (!pending.next() || pending.next()->seq != 3) return 1;

    Writer wire;
    wire.count(1);
    write_event(wire, 4, dma);
    wire.count(3);
    write_event(wire, 3, alarm);
    write_event(wire, 5, retry);
    write_event(wire, 6, deletion);
    if (checkpoint.out != wire.out) return 2;
    for (bool masked : {false, true}) {
        Reader reader(wire.out.data(), wire.out.size());
        ScheduledJobs restored;
        restored.state(reader, handlers);
        reader.require_end();
        Writer resaved;
        restored.state(resaved, handlers);
        if (resaved.out != wire.out) return 3;
        if (masked) {
            if (!restored.next(false) || restored.pop(false).job.kind != kJobDmaDone || restored.next(false)) return 4;
        }
        if (!restored.next() || restored.pop().job.kind != kJobAlarm) return 5;
        if (!masked && (!restored.next() || restored.pop().job.kind != kJobDmaDone)) return 6;
        if (!restored.next()) return 7;
        auto bind = restored.pop().job;
        if (bind.kind != kJobSifBindRetry || bind.a != retry.a || bind.b != retry.b ||
            bind.c != retry.c || bind.d != retry.d) return 8;
        if (!restored.next() || restored.pop().job.kind != kJobDeleteThread || restored.next()) return 9;
    }
    for (auto kind : {kJobCount, kJobHardTimer, kJobDmaDone}) {
        Writer bad;
        bad.count(0);
        bad.count(1);
        write_event(bad, 1, {kind});
        if (!rejected(bad)) return 10; // out of range, unregistered or in the wrong heap
    }
    Writer unordered;
    unordered.count(0);
    unordered.count(2);
    write_event(unordered, 2, alarm);
    write_event(unordered, 1, retry);
    if (!rejected(unordered)) return 11;
}
