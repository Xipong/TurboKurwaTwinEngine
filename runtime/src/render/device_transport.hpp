#pragma once
#include "ps2/machine.hpp"
#include "render/packet_lanes.hpp"
#include "render/queue_wait.hpp"
#include <chrono>
#include <cstring>
#include <exception>
#include <functional>

namespace ps2::packet_queue {

// One synchronous caller per SPSC producer. A VU call may run while the
// EE's request is still in the input ring, so they cannot share an ACK.
// Keep the wake words on the transport, not on the caller's stack: after
// publishing completion the consumer may still be inside notify_one().
class RenderBarrier {
    struct Request {
        const std::function<void()> &work;
        std::atomic<std::uint32_t> &completed;
        std::exception_ptr error;
    };
    std::atomic<std::uint32_t> ee_{}, vu_{};
    std::uint32_t command_;
public:
    explicit RenderBarrier(std::uint32_t command) : command_(command) {}

    void operator()(const std::function<void()> &work) {
        if (!active() || role() == Role::Render) return work();
        auto &completed = role() == Role::Vu ? vu_ : ee_;
        const auto seen = completed.load(std::memory_order_relaxed);
        Request request{work, completed, {}};
        auto *target = &request;
        auto &ring = outbox();
        ring.post(command_, 0, 0, &target, sizeof target);
        ring.flush(); // A waiting producer cannot finish its held batch.
        while (completed.load(std::memory_order_acquire) == seen)
            queue_wait::wait(completed, seen, -1);
        if (request.error) std::rethrow_exception(request.error);
    }

    static void serve(const std::uint8_t *payload) {
        Request *request;
        std::memcpy(&request, payload, sizeof request);
        auto &completed = request->completed;
        try { request->work(); }
        catch (...) { request->error = std::current_exception(); }
        completed.fetch_add(1, std::memory_order_release);
        queue_wait::notify_one(completed);
    }
};

// Stop at the first picture. A budget exit leaves the peeked packet
// (including its spill allocation) owned by the queue for the next turn.
template<class Dispatch>
Rendered drain(Ring &ring, double budget_ms, Dispatch dispatch) {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    Header header;
    const std::uint8_t *payload = nullptr;
    for (std::uint32_t n = 1; ring.peek(header, payload); ++n) {
        if (!(n & 7u) && std::chrono::duration<double, std::milli>(Clock::now() - start).count() > budget_ms)
            return Rendered::busy;
        const bool presented = dispatch(header, payload);
        ring.pop(header);
        if (presented) return Rendered::presented;
    }
    return Rendered::idle;
}

} // namespace ps2::packet_queue