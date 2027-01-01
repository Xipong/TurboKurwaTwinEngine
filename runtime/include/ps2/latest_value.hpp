#pragma once
#include <array>
#include <atomic>
#include <utility>

namespace ps2 {
// Single producer and single consumer. Unlike PublishedLease this is a
// coalescing, consumable notification, with no allocation or read pin.
// The consumer owns the observed slot until its next successful observe().
template<class T> class LatestValue {
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    std::array<T,3> slots_{};
    static constexpr unsigned updated=4;
    unsigned writing_{},reading_{1};
    std::atomic<unsigned> middle_{2};
public:
    void publish(T value) {
        slots_[writing_]=std::move(value);
        writing_=middle_.exchange(writing_|updated,std::memory_order_acq_rel)&~updated;
        // Retire the displaced payload only after making its successor visible.
        slots_[writing_]={};
    }
    T *observe() {
        if(!(middle_.load(std::memory_order_acquire)&updated))return nullptr;
        reading_=middle_.exchange(reading_,std::memory_order_acq_rel)&~updated;
        return &slots_[reading_];
    }
};
} // namespace ps2
