#pragma once
// Opt-in scalar diagnostics only. Never owns PCM, guest state or a clock.
#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <limits>
#include <mutex>
namespace ps2::audio_clock {
struct Snapshot {
    std::uint64_t epoch{}, iop_cycles{}, output_frames{}, sink_frames{};
    std::array<std::uint64_t,2> accepted{},consumed{},queued{},padding{},discarded{};
    bool valid{};
};
namespace detail {
inline std::atomic<bool> enabled{},lost{};
inline std::mutex mutex;
inline Snapshot value{};
inline bool add(std::uint64_t &v,std::uint64_t n) {
    if(n>std::numeric_limits<std::uint64_t>::max()-v){lost=true;return false;}
    v+=n;return true;
}
template<class F> inline void update(F f) noexcept {
    if(!enabled.load(std::memory_order_relaxed))return;
    try {
        std::unique_lock lock(mutex,std::try_to_lock);
        if(!lock.owns_lock()){lost=true;return;}
        f(value);
    } catch(...) {lost=true;}
}
}
// Configure only with execution stopped; no waiting on audio/device callbacks.
inline void configure(bool enable) {
    detail::enabled=false;
    std::lock_guard lock(detail::mutex);
    detail::value={};detail::value.epoch=1;detail::value.valid=enable;
    detail::lost=false;detail::enabled=enable;
}
inline bool enabled() noexcept {return detail::enabled.load(std::memory_order_relaxed);}
inline void discontinuity(bool loading=false) noexcept {
    detail::update([&](Snapshot &v){
        auto epoch=v.epoch;
        if(!detail::add(epoch,1))return;
        v={};v.epoch=epoch;v.valid=true;
        if(loading)detail::lost=true; // restored queue baseline is not observed
        // Lost updates remain sticky until explicit configure, not hidden by reset.
    });
}
inline void accepted(unsigned core,std::uint64_t frames,std::uint64_t queued,std::uint64_t cycles) noexcept {
    detail::update([&](Snapshot &v){
        if(core>=2||!detail::add(v.accepted[core],frames)){detail::lost=true;return;}
        v.queued[core]=queued;v.iop_cycles=cycles;
    });
}
// Alignment adds silence to the queue. An explicit ADMA-off clear discards
// only unread frames. Neither operation changes how much PCM was accepted.
inline void rebase(unsigned core,std::uint64_t queued,std::uint64_t cycles) noexcept {
    detail::update([&](Snapshot &v){
        if(core>=2){detail::lost=true;return;}
        if(queued>=v.queued[core])detail::add(v.padding[core],queued-v.queued[core]);
        else detail::add(v.discarded[core],v.queued[core]-queued);
        v.queued[core]=queued;v.iop_cycles=cycles;
    });
}
inline void output(std::uint64_t cycles,std::uint64_t frames,
                   std::array<std::uint64_t,2> consumed,std::array<std::uint64_t,2> queued,bool sink) noexcept {
    detail::update([&](Snapshot &v){
        for(unsigned c=0;c<2;++c){detail::add(v.consumed[c],consumed[c]);v.queued[c]=queued[c];}
        detail::add(v.output_frames,frames);if(sink)detail::add(v.sink_frames,frames);
        v.iop_cycles=cycles;
    });
}
inline Snapshot snapshot() noexcept {
    if(!enabled())return {};
    try {
        std::unique_lock lock(detail::mutex,std::try_to_lock);
        if(!lock.owns_lock())return {};
        auto result=detail::value;
        result.valid=result.valid&&!detail::lost.load();return result;
    } catch(...) {return {};}
}

// Session owner only, after the last SPU tick. A sink delivery says nothing
// about when a physical device played those frames.
inline void report() {
    const auto v = snapshot();
    std::fprintf(stderr, "[audio-clock] valid=%u epoch=%" PRIu64 " iop_cycles=%" PRIu64
                 " output_frames=%" PRIu64 " sink_frames=%" PRIu64 "\n",
                 unsigned(v.valid), v.epoch, v.iop_cycles, v.output_frames, v.sink_frames);
    for (unsigned c = 0; c < 2; ++c)
        std::fprintf(stderr, "[audio-clock] core=%u accepted=%" PRIu64 " consumed=%" PRIu64
                     " queued=%" PRIu64 " discarded=%" PRIu64 " padding=%" PRIu64 "\n",
                     c, v.accepted[c], v.consumed[c], v.queued[c], v.discarded[c], v.padding[c]);
}
} // namespace ps2::audio_clock
