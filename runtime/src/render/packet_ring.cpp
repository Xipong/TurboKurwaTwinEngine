#include "render/packet_ring.hpp"
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <thread>
#include "render/queue_wait.hpp"
#include "render/queue_stats.hpp"

namespace ps2::packet_queue {
namespace {
constexpr std::uint32_t kWrap = 0;
constexpr std::uint64_t align16(std::uint64_t n) { return (n + 15) & ~15ull; }
Ring g_render, g_vu;
}
#include "render/ring_wait.inl"

Ring &render() { return g_render; }
Ring &vector_unit() { return g_vu; }

void Ring::start(std::size_t capacity) {
    while (capacity & (capacity - 1)) capacity &= capacity - 1;   // a power of two (8 MiB for the drawing thread, 32 MiB for the vector-unit thread), so a position is a mask away
    buffer_ = std::make_unique<std::uint8_t[]>(capacity);
    capacity_ = capacity;
    mask_ = capacity - 1;
    spill_above_ = capacity / 4;
}

void Ring::post(std::uint32_t type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes) {
    if (sizeof(Header) + align16(bytes) > spill_above_) [[unlikely]] post_spilled(type, arg0, arg1, data, bytes);
    else put(Header{type, bytes, arg0, arg1}, data, bytes);
}

// Writes one message (the header and ring_bytes of data) at the head; ring_bytes is never more than a quarter of the ring (post()).
void Ring::put(const Header &header, const void *data, std::uint32_t ring_bytes) {
    const std::uint64_t need = sizeof(Header) + align16(ring_bytes);
    std::uint64_t head = write_;
    const std::uint64_t pos = head & mask_;
    const std::uint64_t pad = pos + need > capacity_ ? capacity_ - pos : 0;
    // Room up to the tail read last time; only when that is not enough is the consumer's tail read again (a line the other core writes).
    // need <= capacity / 4, so the tail waited for is never past the head: with a wrap pos > capacity - need >= need.
    if (head + pad + need - tail_seen_ > capacity_) [[unlikely]] {
        tail_seen_ = tail_.load(std::memory_order_acquire);
        if (head + pad + need - tail_seen_ > capacity_) wait_for_space(head + pad + need - capacity_);
    }
    if (pad) {
        const Header wrap{kWrap, 0, 0, 0};
        std::memcpy(buffer_.get() + pos, &wrap, sizeof wrap);
        head += pad;
    }
    std::uint8_t *at = buffer_.get() + (head & mask_);
    std::memcpy(at, &header, sizeof header);
    if (ring_bytes) std::memcpy(at + sizeof header, data, ring_bytes);
    write_ = head + need;
    if (this == &g_render && qs_on()) count_post(need);
    if (!holding_ || write_ - published_ >= kBatchBytes) publish();
}

// A message too big for the ring: its data goes to a heap copy, the ring carries the header (type marked kSpilled, the real size) and the
// pointer. Never seen in the games measured; it is here so no size can hang or overwrite the ring.
void Ring::post_spilled(std::uint32_t type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes) {
    auto *copy = static_cast<std::uint8_t *>(std::malloc(bytes));
    if (!copy) {
        std::fprintf(stderr, "[queue] out of memory for a message of %u bytes\n", bytes);
        std::abort();
    }
    std::memcpy(copy, data, bytes);
    put(Header{type | kSpilled, bytes, arg0, arg1}, &copy, sizeof copy);
}

void Ring::wait_for_space(std::uint64_t until_tail) {
    const bool stats = this == &g_render && qs_on();
    const auto start = stats ? now_us() : 0;
    await_tail(until_tail);
    if (stats) {
        g_qs.full_waits.fetch_add(1, std::memory_order_relaxed);
        g_qs.full_us.fetch_add(now_us() - start, std::memory_order_relaxed);
    }
}

bool Ring::peek(Header &header, const std::uint8_t *&payload) {
    for (;;) {
        // The producer's head is read again only when every message up to the one read last time is done.
        if (read_ == head_seen_) {
            head_seen_ = head_.load(std::memory_order_acquire);
            if (read_ == head_seen_) {
                if (producer_waiting_.load(std::memory_order_relaxed)) [[unlikely]] wake_producer();
                return false;
            }
        }
        const std::uint64_t pos = read_ & mask_;
        std::memcpy(&header, buffer_.get() + pos, sizeof header);
        if (header.type != kWrap) {
            payload = buffer_.get() + pos + sizeof header;
            spilled_ = nullptr;
            if (header.type & kSpilled) [[unlikely]] {
                header.type &= ~kSpilled;
                std::memcpy(&spilled_, payload, sizeof spilled_);
                payload = spilled_;
            }
            return true;
        }
        read_ += capacity_ - pos;
        tail_.store(read_, std::memory_order_release);
    }
}

// The space goes back with a plain store (release); the producer reads the tail only when its own copy says the ring is full.
void Ring::pop(const Header &header) {
    if (spilled_) [[unlikely]] {   // a heap copy: the ring held only its pointer
        read_ += sizeof(Header) + align16(sizeof spilled_);
        std::free(spilled_);
        spilled_ = nullptr;
    } else {
        read_ += sizeof(Header) + align16(header.bytes);
    }
    tail_.store(read_, std::memory_order_release);
    if (producer_waiting_.load(std::memory_order_relaxed)) [[unlikely]] wake_producer();
}

void Ring::notify_consumer(std::uint32_t) {
    queue_wait::notify_one(posted_);
}

}
