#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

namespace ps2::renderer::gpu {

// One owner serializes acquisition. A returned lease stays with the producer
// until its submission completes and with the CPU reader until it is done.
// Allocation and retirement remain with the device owner.
template<class T> class ReadbackPool {
    using Lease=std::shared_ptr<T>;
    struct Slot {Lease buffer;std::uint64_t capacity{};};
    std::array<Slot,2> slots_{};
public:
    template<class Allocate>
    Lease acquire(std::uint64_t required,Allocate allocate,std::uint64_t resident_min=0) {
        Slot *vacant=nullptr;
        for(auto &slot:slots_) {
            if(slot.buffer && slot.buffer.use_count()!=1)continue;
            if(slot.buffer && slot.capacity>=required)return slot.buffer;
            if(!vacant)vacant=&slot;
        }
        // Never evict a busy mapping or permanently grow the pool on a burst.
        if(!vacant)return allocate(required);
        const auto capacity=std::max(required,resident_min);
        auto buffer=allocate(capacity);
        if(buffer)*vacant={buffer,capacity};
        return buffer;
    }
    void reset() noexcept {slots_={};}
};
} // namespace ps2::renderer::gpu
