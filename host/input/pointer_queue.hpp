#pragma once
#include "ps2/pointer_command.hpp"
#include <array>
#include <cstdint>

namespace desktop_input {
inline constexpr bool is_wheel(PointerAction action) noexcept {
    return action==PointerAction::increment || action==PointerAction::decrement;
}

// One serialized owner. Stamp deferred events before dispatch and check their
// epochs on return. The adapter decides which capabilities and targets survive
// each surface change and when a command can be consumed.
template<unsigned Capacity>
class PointerQueue {
    static_assert(Capacity>0);
    std::array<PointerCommand,Capacity> commands_{};
    unsigned head_{},size_{};
    PointerCommand &queued(unsigned offset) {return commands_[(head_+offset)%Capacity];}
    std::uint32_t captured_target_{};
    std::uint64_t gesture_{},activate_epoch_{},cancel_epoch_{},wheel_epoch_{},hover_epoch_{};
public:
    unsigned room() const {return Capacity-size_;}
    const PointerCommand *front() const {return size_ ? &commands_[head_] : nullptr;}
    void pop() {if(size_) {head_=(head_+1)%Capacity;--size_;}}
    void clear() {size_=0;}
    void capture(std::uint32_t target) {
        if(!++gesture_)++gesture_;
        captured_target_=target;
    }
    void release() {captured_target_=0;}
    std::uint32_t target() const {return captured_target_;}
    std::uint64_t gesture() const {return gesture_;}
    // Clicks belong to one surface publication. A slider gesture can span
    // redraws until its source owner, hit region or coordinate space changes.
    std::uint64_t command_epoch(PointerAction action) const {
        if (action == PointerAction::hover) return hover_epoch_;
        if (action == PointerAction::cancel) return cancel_epoch_;
        if (is_wheel(action)) return wheel_epoch_;
        return action == PointerAction::position ? gesture_ : activate_epoch_;
    }
    // Hover is replaceable motion. A newer point, a click or another input
    // device retires it even if the ordered host dispatcher still holds it.
    void retire_hover() {
        ++hover_epoch_;
        if (size_ && queued(size_-1).action == PointerAction::hover) --size_;
    }
    void retire(bool clicks = true, bool drag = true, bool cancel = false, bool wheel = false) {
        if (!clicks && !drag && !cancel && !wheel) return;
        if (clicks) { ++activate_epoch_; retire_hover(); }
        if (clicks || cancel) ++cancel_epoch_;
        if (clicks || wheel) ++wheel_epoch_;
        if (drag) {
            captured_target_ = 0;
            ++gesture_;
        }
        if (clicks && drag) {
            size_ = 0;
        } else {
            unsigned keep = 0;
            for (unsigned i = 0; i < size_; ++i) {
                const auto action = queued(i).action;
                if (action == PointerAction::position ? drag : clicks) continue;
                if ((cancel && action == PointerAction::cancel) || (wheel && is_wheel(action))) continue;
                if (keep != i) queued(keep) = queued(i);
                ++keep;
            }
            size_ = keep;
        }
    }
    bool push(const PointerCommand &command,bool replace) {
        // A discrete event takes priority over pending hover. A drag retains
        // only its latest position, even after release.
        if(size_ && queued(size_-1).action==PointerAction::hover)--size_;
        if(replace || command.action==PointerAction::position)clear();
        if(!room())return false;
        queued(size_++)=command;
        return true;
    }
};
} // namespace desktop_input
