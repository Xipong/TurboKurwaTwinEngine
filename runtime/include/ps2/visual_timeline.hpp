#pragma once
#include "ps2/visual_time.hpp"
#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <utility>

namespace ps2::visual_state {
using scene_source::VisualTime;

inline bool ordered(VisualTime a,VisualTime b) noexcept {
    return a && a.epoch==b.epoch && b.time_ns>a.time_ns;
}

// 0 and 1 select exact authored states, including their discrete resources.
// A cut holds the old state until its event. A reset has no earlier state.
inline float phase(VisualTime a,VisualTime b,std::int64_t time_ns,bool continuous=true) noexcept {
    if(!ordered(a,b) || time_ns>=b.time_ns)return 1.f;
    if(!continuous || time_ns<=a.time_ns)return 0.f;
    // Rounding an interior fraction to 1 would expose the next state early.
    constexpr float last_interior=0x1.fffffep-1f;
    return std::min(last_interior,float(double(time_ns-a.time_ns)/double(b.time_ns-a.time_ns)));
}

template<class Segment>
bool covers_time(std::span<const std::shared_ptr<const Segment>> leaves,std::int64_t time_ns) noexcept {
    if(leaves.empty())return false;
    const auto &first=*leaves.front();
    // Future samples hold the most recently authored value. Earlier samples
    // need a retained segment; a compacted live channel cannot supply them.
    return time_ns>=(ordered(first.begin,first.end) ? first.begin.time_ns : first.end.time_ns);
}
// Retain immutable intervals over a bounded time window. Copy only their
// leases so the previous history can retire independently of this view.
template<class Segment> class CoefficientHistory {
public:
    using Leaf=std::shared_ptr<const Segment>;
    using View=std::span<const Leaf>;
    CoefficientHistory(Leaf leaf,const CoefficientHistory *previous,
                       std::int64_t history_ns=scene_source::visual_history_ns) {
        View prior=previous ? previous->view() : View{};
        const auto time=leaf->end;
        if(!prior.empty()) {
            const auto last=prior.back()->end;
            if(time.epoch!=last.epoch || time.time_ns<last.time_ns)prior={};
            else if(time.time_ns==last.time_ns)prior=prior.first(prior.size()-1);
        }
        // Preserve the interval crossing the oldest supported sample.
        const auto oldest=time.time_ns-history_ns;
        while(prior.size()>1 && prior[1]->end.time_ns<=oldest)prior=prior.subspan(1);
        if(!prior.empty())previous_end_=prior.back()->end.time_ns;
        size_=prior.size()+1;
        if(size_>inline_.size())overflow_=std::make_unique<Leaf[]>(size_);
        auto *out=overflow_ ? overflow_.get() : inline_.data();
        std::copy(prior.begin(),prior.end(),out);
        out[prior.size()]=std::move(leaf);
    }
    View view() const noexcept {return {overflow_ ? overflow_.get() : inline_.data(),size_};}
    const Leaf &last_segment() const noexcept {return view().back();}
    std::size_t segment_index(std::int64_t time_ns) const noexcept {
        // The latest interval is the common case. An exact boundary still
        // belongs to the preceding author, including a field-mask change.
        if(size_==1 || time_ns>previous_end_)return size_-1;
        const auto leaves=view();
        const auto at=std::lower_bound(leaves.begin(),leaves.end(),time_ns,[](const auto &leaf,std::int64_t time) {
            return leaf->end.time_ns<time;
        });
        return at==leaves.end() ? leaves.size()-1 : std::size_t(at-leaves.begin());
    }
    const Leaf &leaf_at(std::int64_t time_ns) const noexcept {
        return view()[segment_index(time_ns)];
    }
    const Segment &segment_at(std::int64_t time_ns) const noexcept {
        return *leaf_at(time_ns);
    }
    bool held() const noexcept {
        return size_==1 && !ordered(last_segment()->begin,last_segment()->end);
    }
    bool covers(std::int64_t time_ns) const noexcept {return covers_time<Segment>(view(),time_ns);}
private:
    // Two ticks of history and the preceding endpoint fit inline at 60 Hz.
    std::array<Leaf,3> inline_{};
    std::unique_ptr<Leaf[]> overflow_;
    std::size_t size_{};
    std::int64_t previous_end_{};
};
} // namespace ps2::visual_state
