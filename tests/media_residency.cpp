#include "ps2/range_reader.hpp"
#include "ps2/replay_cache.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {
thread_local bool mixing{};
}

// Catch even transient list-node allocations during playback, not just growth
// in the number of resident entries.
void *operator new(std::size_t n) {
    if (mixing) std::abort();
    if (auto *p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }

namespace {
using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;

struct Trace {
    std::thread::id owner = std::this_thread::get_id();
    std::promise<void> entered, resume;
    Bytes offsets;
};
struct Source {
    std::shared_ptr<const Bytes> data;
    Trace &trace;
    std::uint64_t size = data->size();
    void read(std::uint64_t offset, std::uint8_t *out, std::size_t n) const {
        assert(std::this_thread::get_id() != trace.owner);
        trace.offsets.push_back(static_cast<std::uint8_t>(offset));
        if (!offset) {
            trace.entered.set_value();
            trace.resume.get_future().wait();
        }
        if (offset == 4) throw std::runtime_error("read failed");
        std::copy_n(data->data() + offset, n, out);
    }
};

void ranges() {
    Trace trace;
    ps2::RangeReader<Source, 5> reader;
    auto old = std::make_shared<const Bytes>(Bytes{90});
    std::weak_ptr<const Bytes> backing = old;
    reader.submit(0, {old, trace}, 0, 1);
    trace.entered.get_future().wait();
    assert(reader.result(0).wait_for(0s) == std::future_status::timeout);
    reader.cancel(0);
    old.reset();
    assert(!reader.result(0).valid() && !backing.expired());
    try { reader.take(0); assert(false); } catch (const std::logic_error &) {}

    Source current{std::make_shared<const Bytes>(Bytes{10, 11, 12, 13, 14, 15}), trace};
    reader.submit(1, current, 5, 1);
    reader.submit(3, current, 3, 2);
    reader.submit(2, current, 5, 1);
    reader.cancel(2);
    reader.submit(1, current, 1, 2); // replacement moves behind the other slot
    reader.submit(0, current, 4, 1); // failure must not stop the next request
    reader.submit(2, current, 2, 1);
    reader.submit(4, current, 5, 1);
    reader.submit(4, current, current.size, 0);
    assert(reader.result(4).wait_for(0s) == std::future_status::ready);
    assert(reader.take(4).empty());
    for (auto offset : {current.size, UINT64_MAX}) {
        try { reader.submit(1, current, offset, 1); assert(false); }
        catch (const std::out_of_range &) {}
    }
    assert(reader.result(1).wait_for(0s) == std::future_status::timeout);
    trace.resume.set_value();
    // Join the last request first. Scheduling order must not depend on which
    // consumer polls, or on slot number, and no canceled bytes may reappear.
    assert(reader.take(2) == Bytes{12});
    assert(trace.offsets == Bytes({0, 3, 1, 4, 2}));
    assert(backing.expired());
    assert(reader.take(3) == Bytes({13, 14}));
    assert(reader.take(1) == Bytes({11, 12}));
    try { reader.take(0); assert(false); } catch (const std::runtime_error &) {}
    assert(!reader.result(0).valid());
}

struct Clip {
    Bytes encoded;
    std::size_t cost;
    std::size_t footprint() const { return cost; }
};
using Lease = std::shared_ptr<const Clip>;
Lease make_clip(Bytes bytes, std::size_t cost) {
    return std::make_shared<const Clip>(Clip{std::move(bytes), cost});
}

void replay() {
    const auto a = make_clip({1, 2}, 3), b = make_clip({2, 3}, 3), c = make_clip({3, 4}, 5);
    const auto changed = make_clip({1, 9}, 3), oversized = make_clip({7}, 7), unverified = make_clip({}, 1);
    ps2::audio::ReplayCache<Clip, 2> cache(6);
    cache.reset(3);
    mixing = true;
    cache.remember(0, a);
    auto previous = cache.candidate(0);
    assert(!cache.candidate(0).match(changed->encoded)); // same key and length, stale bytes
    assert(!cache.candidate(0).match(std::span(a->encoded).first(1)));
    cache.remember(1, b);
    cache.remember(1, b);
    cache.remember(2, c);
    cache.remember(2, c);
    cache.remember(2, c); // would beat A but tie B: neither may be evicted
    assert(cache.candidate(0).match(a->encoded) == a);
    assert(cache.candidate(1).match(b->encoded) == b);
    assert(!cache.candidate(2).match(c->encoded));
    cache.remember(2, c);
    assert(!cache.candidate(0).match(a->encoded) && !cache.candidate(1).match(b->encoded));
    assert(cache.candidate(2).match(c->encoded) == c);
    cache.remember(2, oversized);
    assert(!cache.candidate(2).match(c->encoded) && !cache.candidate(2).match(oversized->encoded));
    cache.remember(0, a);
    cache.remember(0, changed);
    assert(cache.candidate(0).match(changed->encoded) == changed);
    cache.remember(0, unverified);
    assert(!cache.candidate(0).match(changed->encoded));
    mixing = false;
    cache.reset(3);
    assert(previous.match(a->encoded) == a); // worker lease outlives eviction and reset

    // Entry pressure alone: a hit promotes A; the older B loses only after
    // the demand decay boundary (third publication starts another epoch).
    ps2::audio::ReplayCache<Clip, 2, 2> tiny(100);
    tiny.reset(3);
    mixing = true;
    tiny.remember(0, a);
    tiny.remember(1, b);
    tiny.remember(0, a);
    tiny.remember(2, c);
    assert(!tiny.candidate(2).match(c->encoded));
    tiny.remember(2, c);
    assert(!tiny.candidate(2).match(c->encoded));
    tiny.remember(2, c);
    assert(tiny.candidate(0).match(a->encoded) == a);
    assert(!tiny.candidate(1).match(b->encoded));
    assert(tiny.candidate(2).match(c->encoded) == c);
    mixing = false;
    tiny.reset(3);
    assert(!tiny.candidate(0).match(a->encoded) && !tiny.candidate(2).match(c->encoded));

    tiny.remember(1, make_clip({1, 2}, 3));
    auto in_flight = tiny.candidate(1);
    tiny.reset();
    assert(!tiny.candidate(1).match(a->encoded));
    assert(in_flight.match(a->encoded)); // last reference, no live cache or caller lease
}
} // namespace

int main() {
    ranges();
    replay();
}
