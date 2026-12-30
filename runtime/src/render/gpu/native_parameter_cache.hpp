#pragma once
#include "at1_hd_xxhash.h"
#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>

namespace ps2::renderer::gpu::hw {

// One owner, one binding lifetime. Only pass completely initialized
// parameter bytes. The sample may contain signed zero or NaN payloads.
template<class Uniform,class Binding,std::size_t Slots>
class NativeParameterCache {
    static_assert(Slots>0 && std::is_trivially_copyable_v<Uniform>);
    static_assert(std::is_nothrow_move_constructible_v<Binding>);
    struct Entry {
        std::array<std::byte,sizeof(Uniform)> bytes;
        Binding binding;
        Entry(const Uniform &uniform,Binding value) noexcept:binding(std::move(value)) {
            std::memcpy(bytes.data(),&uniform,sizeof(uniform));
        }
        bool matches(const Uniform &uniform) const {
            return !std::memcmp(bytes.data(),&uniform,sizeof(uniform));
        }
    };
    std::array<std::optional<Entry>,Slots> entries_;
    std::size_t last_{};
public:
    const Binding &acquire(const Uniform &uniform,auto make) {
        const auto &last=entries_[last_];
        if(last && last->matches(uniform))return last->binding;
        // A two-entry working set needs only one additional comparison.
        std::size_t index=0;
        if constexpr(Slots==2)index=last_^1;
        if constexpr(Slots>2)index=XXH3_64bits(&uniform,sizeof(uniform))%Slots;
        auto &slot=entries_[index];
        if(index!=last_ && slot && slot->matches(uniform)) {
            last_=index;
            return slot->binding;
        }
        // A failed upload must leave the preceding binding reusable.
        auto value=make();
        slot.emplace(uniform,std::move(value));
        last_=index;
        return slot->binding;
    }
};

} // namespace ps2::renderer::gpu::hw
