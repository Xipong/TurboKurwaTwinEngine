#include "../runtime/src/render/ordered_pages.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include <bit>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace ps2::renderer::queue {
enum Type { kWork, kObserve, kVblank, kPresent };
struct Header { Type type; unsigned arg0, arg1; };
enum class JournalEffect { none, invalidate, observe };
JournalEffect journal_effect(Type t) { return t==kObserve ? JournalEffect::observe : JournalEffect::none; }
#include "ps2/scene_journal.inl"

// A deterministic single-thread binding. No wait should be needed: source
// seals and clock edges must not consume the final work slot.
#ifdef _WIN32
struct Ring::DeadlineWait {};
Ring::Ring() = default;
Ring::~Ring() = default;
#endif
Ring g_render;
bool qs_on() { return false; }
void count_post(std::uint64_t) {}
void Ring::publish() { head_.store(published_=write_); }
void Ring::wake() { ++posted_; }
void Ring::wake_producer() { std::abort(); }
void Ring::wait_for_space(std::uint64_t) { std::abort(); }
#include "ps2/scene_journal_impl.inl"

void journal() {
    Ring ring;
    ring.start(1);
    ring.prepare_operand<unsigned>()=23;
    auto receipt=ring.defer_post({kWork,1,0});
    if (!ring.replace_deferred_operand(receipt,{kWork,2,0},42)) std::abort();
    if (ring.try_post({kWork,3,0}) || !ring.empty()) std::abort();
    ring.publish_vblank(77);
    ring.publish_vblank(5);
    ring.seal(std::make_unique<Ring::Picture>(5,0));
    ring.seal(std::make_unique<Ring::Picture>(5,1));
    Header h{};
    if (!ring.peek(h) || h.type!=kWork || h.arg0!=2 || ring.front_operand<int>()!=42) std::abort();
    ring.pop();
    if (!ring.peek(h) || h.type!=kVblank || h.arg0!=5 || ring.vblank_intervals()!=2) std::abort();
    ring.publish_vblank(6);
    ring.post({kObserve,0,0});
    if (!ring.peek(h) || h.arg0!=5 || !ring.observation_pending()) std::abort();
    ring.pop();
    for (unsigned i=0;i!=2;++i) {
        if (!ring.peek(h) || h.type!=kPresent || h.arg1!=i || ring.consumed_work()!=1) std::abort();
        ring.pop();
    }
    if (!ring.peek(h) || h.type!=kVblank || h.arg0!=6 || ring.vblank_intervals()!=1) std::abort();
    ring.pop();
    if (!ring.peek(h) || h.type!=kObserve) std::abort();
    ring.pop();
    if (!ring.empty() || ring.observation_pending()) std::abort();
}
}

namespace {
struct Slot;
using Pages = ps2::renderer::queue::OrderedPages<Slot>;
struct Slot {
    unsigned sequence;
    Pages::Operand operand;
};
struct Large {
    // Force the second append onto a different typed block.
    std::array<char, 512> padding;
    std::shared_ptr<int> lease;
};

void reservations() {
    Pages pages;
    pages.start(2);
    const auto cursor = pages.producer_cursor();
    auto first = pages.append_operand<Large>(0);
    auto second = pages.append_operand<Large>(1);
    auto lease = std::make_shared<int>(17);
    first.get<Large>()->lease = second.get<Large>()->lease = lease;
    second.cancel();
    first.cancel();
    if (first || second || lease.use_count() != 1) std::abort();

    for (unsigned i = 0; i != 2; ++i) {
        auto value = pages.append_operand<Large>(i);
        if (value.get<Large>()->lease || value.get<int>()) std::abort();
        value.get<Large>()->lease = lease;
        pages.producer_at(i) = {i, value};
    }
    // The next reservation is refused. Its page must not have advanced
    // the producer, and the previous unpublished marker remains editable.
    auto refused = pages.append_operand<Large>(2);
    refused.get<Large>()->lease = lease;
    refused.cancel();
    pages.producer_existing(1).sequence = 11;
    auto next = pages.append_operand<int>(2);
    *next.get<int>() = 21;
    pages.producer_at(2) = {2, next};
    const unsigned expected[] = {0, 11, 2};
    unsigned visited = 0;
    if (!pages.all(cursor, 0, 3, [&](const Slot &slot) {
            return slot.sequence == expected[visited++];
        }) || visited != 3) std::abort();
    for (unsigned i = 0; i != 2; ++i) {
        auto &slot = pages.consumer_at(i);
        if (slot.operand.get<Large>()->lease != lease) std::abort();
        slot.operand.retire();
    }
    if (lease.use_count() != 1 || pages.consumer_page_end() != 2) std::abort();
    auto &slot = pages.consumer_at(2);
    if (*slot.operand.get<int>() != 21) std::abort();
    slot.operand.retire();
    // Recycle the drained page for a new generation of the original type.
    pages.producer_at(3) = {3, {}};
    auto recycled = pages.append_operand<Large>(4);
    if (recycled.get<Large>()->lease) std::abort();
    recycled.get<Large>()->lease = lease;
    pages.producer_at(4) = {4, recycled};
    pages.consumer_at(4).operand.retire();
    if (lease.use_count() != 1) std::abort();
}

void single_producer_consumer() {
    Pages pages;
    pages.start(7);
    std::atomic<unsigned> published{};
    constexpr unsigned count = 16384;
    std::thread consumer([&] {
        for (unsigned i = 0; i != count; ++i) {
            while (published.load(std::memory_order_acquire) <= i) std::this_thread::yield();
            auto &slot = pages.consumer_at(i);
            if (slot.sequence != i || *slot.operand.get<unsigned>() != ~i) std::abort();
            slot.operand.retire();
        }
    });
    for (unsigned i = 0; i != count; ++i) {
        auto value = pages.append_operand<unsigned>(i);
        *value.get<unsigned>() = ~i;
        pages.producer_at(i) = {i, value};
        published.store(i + 1, std::memory_order_release);
    }
    consumer.join();
}
}

int main() {
    ps2::renderer::queue::journal();
    reservations();
    single_producer_consumer();
    std::puts("Ordered pages PASS");
}
