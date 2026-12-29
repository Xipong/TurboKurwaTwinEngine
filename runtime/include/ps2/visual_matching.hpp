#pragma once
#include "ps2/visual_time.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace ps2::visual_state {

// Count and pack coarse hints in two linear scans. Only dense buckets
// need a full key. Every hit still requires the caller's equality proof.
class CandidateIndex {
public:
    struct Entry {
        std::uint64_t hash;
        unsigned index;
        bool partitioned;
    };

    CandidateIndex(std::size_t count,auto hint) {
        if(count>(1u<<30))throw std::length_error("Too many visual candidates");
        const auto buckets=std::bit_ceil(unsigned(count)*2);
        mask_=buckets-1;
        offsets_.resize(buckets+1);
        rows_.resize(count);
        for(unsigned i=0;i<count;++i)++offsets_[hint(i)&mask_];
        unsigned total=0;
        for(auto &offset:offsets_) {total+=offset;offset=total;}
        for(unsigned i=0;i<count;++i) {
            const auto key=hint(i);
            rows_[--offsets_[key&mask_]]={key,i,false};
        }
    }

    std::span<const Entry> candidates(std::uint64_t hint,auto left_key,auto right_key) {
        const auto bucket=unsigned(hint)&mask_;
        auto block=std::span(rows_).subspan(offsets_[bucket],offsets_[bucket+1]-offsets_[bucket]);
        if(block.size()<=8)return block;
        // The bucket owns a disjoint range, so sorting in place needs
        // neither a second copy of the entries nor an out-of-line hash map.
        if(!block.front().partitioned) {
            for(auto &row:block)row.hash=right_key(row.index);
            std::ranges::sort(block,{},&Entry::hash);
            block.front().partitioned=true;
        }
        return std::ranges::equal_range(block,left_key(),{},&Entry::hash);
    }
private:
    std::vector<unsigned> offsets_;
    std::vector<Entry> rows_;
    unsigned mask_;
};

// Certify geometric matches in both directions. A greedy claim can attach a
// repeated mesh to the wrong instance merely because of packet order.
class MutualMatches {
    struct Best {
        unsigned index=~0u;
        float cost;
        explicit Best(float limit):cost(limit) {}
        void offer(unsigned id,float distance) {
            if(distance<cost) {cost=distance;index=id;}
            else if(distance==cost) index=~0u;
        }
    };
    std::vector<Best> left_,right_;
public:
    MutualMatches(unsigned left,unsigned right,float limit):left_(left,Best(limit)),right_(right,Best(limit)) {}
    void offer(unsigned left,unsigned right,float distance) {
        left_[left].offer(right,distance);right_[right].offer(left,distance);
    }
    unsigned match(unsigned left) const {
        const auto right=left_[left].index;
        return right!=~0u && right_[right].index==left ? right : ~0u;
    }
};

// Compare homogeneous X, Y and W. Two points on the eye plane contribute
// zero. Any nonfinite delta or distance rejects the whole match, even on
// that plane. Z does not participate in this screen-motion metric.
inline float mean_clip_distance(std::span<const scene_source::Vector> a,
                                std::span<const scene_source::Vector> b) {
    constexpr float invalid=std::numeric_limits<float>::infinity();
    if(a.empty() || a.size()!=b.size())return invalid;
    const auto count=a.size();
    std::size_t i=0;
    float sum=0;
#if defined(__SSE2__)
    const auto magnitude=_mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const auto zero=_mm_setzero_ps(),one=_mm_set1_ps(1),infinity=_mm_set1_ps(invalid);
    // Four independent divides. Preserve scalar accumulation order, ties
    // and the zero contribution of a pair on the eye plane.
    for(;i+4<=count;i+=4) {
        const auto a0=_mm_loadu_ps(a[i].data()),a1=_mm_loadu_ps(a[i+1].data());
        const auto a2=_mm_loadu_ps(a[i+2].data()),a3=_mm_loadu_ps(a[i+3].data());
        const auto b0=_mm_loadu_ps(b[i].data()),b1=_mm_loadu_ps(b[i+1].data());
        const auto b2=_mm_loadu_ps(b[i+2].data()),b3=_mm_loadu_ps(b[i+3].data());
        // Gather only W. Subtract the two XY pairs before deinterleaving.
        const auto weights=[](auto p,auto q,auto r,auto s) {
            return _mm_shuffle_ps(_mm_unpackhi_ps(p,q),_mm_unpackhi_ps(r,s),_MM_SHUFFLE(3,2,3,2));
        };
        const auto aw=weights(a0,a1,a2,a3),bw=weights(b0,b1,b2,b3);
        const auto w=_mm_max_ps(_mm_and_ps(aw,magnitude),_mm_and_ps(bw,magnitude));
        const auto eye=_mm_cmpeq_ps(w,zero);
        const auto ab=_mm_unpacklo_ps(_mm_sub_ps(a0,b0),_mm_sub_ps(a1,b1));
        const auto cd=_mm_unpacklo_ps(_mm_sub_ps(a2,b2),_mm_sub_ps(a3,b3));
        const auto x=_mm_and_ps(_mm_movelh_ps(ab,cd),magnitude);
        const auto y=_mm_and_ps(_mm_movehl_ps(cd,ab),magnitude);
        const auto d=_mm_add_ps(_mm_add_ps(x,y),_mm_and_ps(_mm_sub_ps(aw,bw),magnitude));
        float lane[4];
        if(_mm_movemask_ps(eye)) {
            // MAXPS can return zero when the other W was NaN. Keep its
            // nonfinite delta so an invalid lane cannot become a perfect hit.
            const auto skip=_mm_and_ps(eye,_mm_cmplt_ps(d,infinity));
            _mm_storeu_ps(lane,_mm_div_ps(_mm_andnot_ps(skip,d),_mm_or_ps(w,_mm_and_ps(eye,one))));
        } else _mm_storeu_ps(lane,_mm_div_ps(d,w));
        for(float v:lane)sum+=v;
        if(count==4)return sum<invalid ? sum*.25f : invalid;
    }
#endif
    for(;i<count;++i) {
        const auto &x=a[i],&y=b[i];
        const float w=std::max(std::abs(x[3]),std::abs(y[3]));
        const float d=std::abs(x[0]-y[0])+std::abs(x[1]-y[1])+std::abs(x[3]-y[3]);
        if(w==0) {
            if(!std::isfinite(d))return invalid;
        } else sum+=d/w;
    }
    return std::isfinite(sum) ? sum/count : invalid;
}

} // namespace ps2::visual_state
