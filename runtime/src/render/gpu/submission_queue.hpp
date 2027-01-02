#pragma once

#include <at1/vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <stdexcept>

namespace ps2::renderer::gpu {

// One borrowed device timeline, serialized by an owner handoff or a turn lock.
// A returned CPU turn is not proof that its GPU readers have completed.
template<unsigned Capacity>
class SubmissionQueue {
    static_assert(Capacity > 0);
    using Fence = At1VkSubmissionIndex;
    At1VkDevice device_{};
    std::array<Fence, Capacity> fences_{};
    unsigned next_{}, size_{};
    Fence completed_{};
    bool blocked_{};

    void retire_prefix(Fence observed) {
        const auto done = std::min(last, observed);
        if (done <= completed_) return;
        if (done < last) partial_retirements.fetch_add(1, std::memory_order_relaxed);
        completed_ = done;
        while (size_ && oldest() <= done) --size_;
    }

public:
    static constexpr unsigned limit = Capacity;
    Fence last{}; // published receipt survives full retirement
    std::atomic<std::uint64_t> partial_retirements{};

    // Only rebind after draining the old owner. Diagnostics span device epochs.
    void bind(At1VkDevice device) {
        device_ = device;
        last = completed_ = 0;
        next_ = size_ = 0;
        blocked_ = false;
    }
    unsigned size() const { return size_; }
    Fence oldest() const { return size_ ? fences_[(next_ + limit - size_) % limit] : 0; }
    unsigned credits(unsigned budget = limit) const {
        if (!budget || budget > limit) throw std::invalid_argument("Invalid GPU submission budget");
        return size_ < budget ? budget - size_ : 0;
    }

    // A recorder concurrent with the worker can only inspect published data.
    // Each outstanding handoff consumes one credit; prove the preceding prefix
    // complete before offering any remaining credits. Never reclaim here.
    static unsigned handoff_credits(At1VkDevice device, unsigned budget, unsigned queued, Fence previous) {
        if (!queued || queued >= budget || budget > limit) return 0;
        return at1VkDeviceObserveCompletedPrefix(device, previous) == previous ? budget - queued : 0;
    }

    void collect() { retire_prefix(at1VkDeviceGetCompletedSubmissionIndex(device_)); }

    // May run without the turn lock: use only the copied target, never the
    // ring. Another submitter can advance the queue while this caller waits.
    static bool wait_for(At1VkDevice device, Fence target) {
        at1VkDevicePoll(device, false, nullptr);
        return at1VkDeviceGetCompletedSubmissionIndex(device) >= target || at1VkDevicePoll(device, true, &target);
    }

    template<class RequireLive, class Service>
    void poll(RequireLive require_live, Service service) {
        at1VkDevicePoll(device_, false, nullptr);
        require_live();
        collect();
        service();
    }

    // Probe only on saturation. Service dependent receipts after each actual
    // collection, including a cached prefix that did not release a credit.
    template<class RequireLive, class Service>
    unsigned available(unsigned budget, RequireLive require_live, Service service) {
        require_live();
        if (!credits(budget)) {
            collect();
            service();
            if (!credits(budget)) poll(require_live, service);
        }
        return credits(budget);
    }

    template<class RequireLive, class Service, class TraceWait>
    void admit(unsigned budget, RequireLive require_live, Service service, TraceWait trace_wait) {
        if (available(budget, require_live, service)) return;
        while (!credits(budget)) {
            const auto target = oldest();
            trace_wait(target, [&] {
                at1VkDevicePoll(device_, true, &target);
                require_live();
                collect();
                service();
            });
        }
    }

    // Admission may precede a driver failure. Validate the returned receipt
    // (including any device-loss callback) before publishing it. A rejection
    // or exception can leave uploads consumed: never retry on this timeline.
    template<class Validate>
    [[nodiscard]] Fence submit(std::span<const At1VkCommandBuffer> batch, Validate validate,
                               At1VkSubmissionAdmissionCallback admitted = nullptr, void *context = nullptr) {
        if (!device_ || blocked_) throw std::logic_error("Unavailable Vulkan submission queue");
        // A handoff can be admitted after the worker's last poll. Observation
        // does not update the poll cache: confirm the prefix without waiting
        // or dispatching completion callbacks before reusing a full slot.
        if (!credits()) retire_prefix(at1VkDeviceObserveCompletedPrefix(device_, last));
        if (!credits()) throw std::logic_error("No admitted Vulkan submission slot");
        blocked_ = true;
        const auto fence = admitted ? at1VkSubmitWithAdmission(device_, batch.size(), batch.data(), admitted, context)
                                    : at1VkSubmit(device_, batch.size(), batch.data());
        validate(fence > last ? fence : 0);
        if (fence <= last) throw std::runtime_error("Invalid Vulkan submission receipt");
        last = fences_[next_] = fence;
        next_ = (next_ + 1) % limit;
        ++size_;
        blocked_ = false;
        return fence;
    }
};

} // namespace ps2::renderer::gpu
