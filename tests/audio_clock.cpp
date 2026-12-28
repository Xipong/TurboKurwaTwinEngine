#include "ps2/audio_clock.hpp"

int main() {
    using namespace ps2::audio_clock;
    configure(false);
    accepted(0, 32, 32, 1);
    if (enabled() || snapshot().valid) return 1;

    configure(true);
    // One core aligns to a 256-frame boundary. The other queues PCM directly.
    rebase(0, 224, 10);
    accepted(0, 256, 480, 10);
    accepted(1, 256, 256, 10);
    output(20, 32, {32, 32}, {448, 224}, false);
    rebase(1, 0, 21);
    output(30, 32, {32, 0}, {416, 0}, true);
    const auto v = snapshot();
    if (!v.valid || v.epoch != 1 || v.iop_cycles != 30 || v.output_frames != 64 || v.sink_frames != 32) return 2;
    if (v.padding[0] != 224 || v.discarded[0] || v.consumed[0] != 64 || v.queued[0] != 416) return 3;
    if (v.padding[1] || v.discarded[1] != 224 || v.consumed[1] != 32 || v.queued[1]) return 4;
    for (unsigned c = 0; c < 2; ++c)
        if (v.accepted[c] != 256 || v.accepted[c] + v.padding[c] != v.consumed[c] + v.queued[c] + v.discarded[c])
            return 5;
    report();

    discontinuity();
    const auto reset = snapshot();
    if (!reset.valid || reset.epoch != 2 || reset.output_frames || reset.accepted[0] || reset.discarded[1]) return 6;
    discontinuity(true);
    if (snapshot().valid) return 7;
    discontinuity();
    if (snapshot().valid) return 8;

    configure(true);
    accepted(0, UINT64_MAX, 0, 42);
    if (!snapshot().valid) return 9;
    accepted(0, 1, 1, 43);
    if (snapshot().valid) return 10;
    configure(true);
    rebase(2, 0, 44);
    if (snapshot().valid) return 11;
}
