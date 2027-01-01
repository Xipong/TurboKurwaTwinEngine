#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace ps2::renderer::gpu {
// A delivery token does not describe pixels.
// A source owner advances the revision only when it writes the bank. Include
// the complete selected rectangle and layout before borrowing a prior seal.
struct SourceSealKey {
    std::uint64_t revision{};
    std::uint32_t epoch{};
    unsigned x{},y{},width{},height{};
    bool field{},wide{};
    bool operator==(const SourceSealKey &) const = default;
};
template<class Sealed> class SourceSealCache {
    std::optional<SourceSealKey> key_;
    Sealed seal_{};
public:
    template<class Make> const Sealed &acquire(SourceSealKey key,Make make) {
        if(!key.revision || !key_ || *key_!=key) {
            auto next=make();
            seal_=std::move(next);
            key_=key;
        }
        return seal_;
    }
    void reset() {key_.reset();seal_={};}
};

// Retain exact sample/retirement evidence, not merely a timestamp. An
// endpoint depends only on the authored frame; an interior pose depends on
// the immutable interval and phase. A cancelled encoder cannot certify paint.
template<class Frame,class Interval> class ReplayReceipt {
    struct Identity {
        std::weak_ptr<const Frame> endpoint;
        std::weak_ptr<const Interval> interval;
        float phase{};
        std::uint64_t publication{};
        bool matches(const std::shared_ptr<const Frame> &frame,
                     const std::shared_ptr<const Interval> &segment,float value,std::uint64_t source) const {
            if(value==0.f || value==1.f)return source && source==publication && frame && endpoint.lock()==frame;
            return value==phase && segment && interval.lock()==segment;
        }
    };
    std::optional<Identity> pending_,painted_;
public:
    void recorded(const std::shared_ptr<const Frame> &frame,
                  const std::shared_ptr<const Interval> &segment,float phase,std::uint64_t source) {
        pending_=phase==0.f || phase==1.f ? Identity{frame,{},phase,source} : Identity{{},segment,phase,0};
    }
    void submitted() { if(pending_)painted_=std::exchange(pending_,{}); }
    bool reusable() const { return bool(painted_); }
    bool matches(const std::shared_ptr<const Frame> &frame,
                 const std::shared_ptr<const Interval> &segment,float phase,std::uint64_t source) const {
        return painted_ && painted_->matches(frame,segment,phase,source);
    }
};

}
