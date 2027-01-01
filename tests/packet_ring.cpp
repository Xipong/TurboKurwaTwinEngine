#include "queue_stress.hpp"
#include "render/packet_ring.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

using namespace ps2::packet_queue;

namespace {

using queue_stress::pattern;
using queue_stress::Read;
constexpr std::uint32_t first_type=1;

int run(std::size_t capacity, std::uint32_t messages, std::uint32_t seed) {
    // Now and then a message bigger than a quarter of the ring, up to twice the ring: it must go through the heap copy (Ring::kSpilled)
    // and arrive in order like any other.
    std::vector<std::uint8_t> data(capacity * 2);
    std::uint32_t spilled = 0;
    auto consume = [&](Ring &ring, std::uint32_t expect) {
        Header h;
        const std::uint8_t *payload = nullptr;
        if (!ring.peek(h, payload)) return Read::empty;
        const std::uint32_t n = h.arg0, bytes = h.bytes;
        bool ok = n == expect && h.type == first_type + (n % 3) && h.arg1 == (n ^ 0x5A5A5A5Au);
        for (std::uint32_t i = 0; ok && i < bytes; ++i) ok = payload[i] == pattern(n, i);
        ring.pop(h);
        return ok ? Read::valid : Read::invalid;
    };
    auto emit = [&](Ring &ring, std::uint32_t n, bool hold, std::mt19937 &rng) {
        if (hold) ring.hold();
        const std::uint32_t r = rng() % 100;
        const bool huge = r == 99 && rng() % 8 == 0;
        const std::uint32_t bytes = r < 10 ? 0 : r < 80 ? rng() % 512 : r < 98 ? rng() % 4096 : huge ? static_cast<std::uint32_t>(capacity / 4 + rng() % (capacity * 7 / 4))
                                                                                      : rng() % static_cast<std::uint32_t>(capacity / 4);
        spilled += 16 + ((bytes + 15) & ~15u) > capacity / 4;
        for (std::uint32_t i = 0; i < bytes; ++i) data[i] = pattern(n, i);
        ring.post(first_type + n % 3, n, n ^ 0x5A5A5A5Au, data.data(), bytes);
    };
    const int failed = queue_stress::run<Ring>(capacity, messages, seed, emit, consume);
    std::printf("%u messages through the heap\n", spilled);
    return failed;
}

}  // namespace

int main(int argc, char **) {
    const bool quick = argc>1;
    int failed = queue_stress::check_wake<Ring>(64u << 10);
    failed |= run(64u << 10, quick ? 200000 : 2000000, 1);
    failed |= run(256u << 10, quick ? 200000 : 2000000, 2);
    failed |= run(1u << 20, quick ? 100000 : 1000000, 3);
    std::printf(failed ? "FAIL\n" : "PASS\n");
    return failed;
}
