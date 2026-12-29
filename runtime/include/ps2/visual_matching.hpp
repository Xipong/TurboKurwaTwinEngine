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

// Compare homogeneous X, Y and W. A crossing of the near plane does
// not justify projecting to screen coordinates before the comparison.
inline float clip_distance(const scene_source::Vector &a,const scene_source::Vector &b) {
    const float w=std::max(std::abs(a[3]),std::abs(b[3]));
    if(!(w>0))return 0;
    return (std::abs(a[0]-b[0])+std::abs(a[1]-b[1])+std::abs(a[3]-b[3]))/w;
}
inline float mean_clip_distance(std::span<const scene_source::Vector> a,
                                std::span<const scene_source::Vector> b) {
    if(a.empty() || a.size()!=b.size())return std::numeric_limits<float>::infinity();
    const auto count=a.size();
    std::size_t i=0;
    float sum=0;
#if defined(__SSE2__)
    const auto magnitude=_mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const auto zero=_mm_setzero_ps(),one=_mm_set1_ps(1);
    // Four independent divides. Preserve scalar accumulation order, ties
    // and the zero contribution of a pair on the eye plane.
    for(;i+4<=count;i+=4) {
        auto ax=_mm_loadu_ps(a[i].data()),ay=_mm_loadu_ps(a[i+1].data());
        auto az=_mm_loadu_ps(a[i+2].data()),aw=_mm_loadu_ps(a[i+3].data());
        auto bx=_mm_loadu_ps(b[i].data()),by=_mm_loadu_ps(b[i+1].data());
        auto bz=_mm_loadu_ps(b[i+2].data()),bw=_mm_loadu_ps(b[i+3].data());
        _MM_TRANSPOSE4_PS(ax,ay,az,aw);
        _MM_TRANSPOSE4_PS(bx,by,bz,bw);
        const auto w=_mm_max_ps(_mm_and_ps(aw,magnitude),_mm_and_ps(bw,magnitude));
        const auto use=_mm_cmpgt_ps(w,zero);
        const auto delta=[&](auto x,auto y){return _mm_and_ps(_mm_sub_ps(x,y),magnitude);};
        const auto d=_mm_add_ps(_mm_add_ps(delta(ax,bx),delta(ay,by)),delta(aw,bw));
        float lane[4];
        _mm_storeu_ps(lane,_mm_div_ps(_mm_and_ps(d,use),_mm_or_ps(w,_mm_andnot_ps(use,one))));
        for(float v:lane)sum+=v;
    }
#endif
    for(;i<count;++i)sum+=clip_distance(a[i],b[i]);
    return sum/count;
}

} // namespace ps2::visual_state
