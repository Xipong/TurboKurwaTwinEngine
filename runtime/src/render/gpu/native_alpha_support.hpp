#pragma once
#include "ps2/native_raster_state.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace ps2::renderer::gpu::hw::alpha_support {

using Point=std::array<double,2>;
using UvQuad=std::array<std::array<float,2>,4>;

struct Bounds {
    Point low{},high{};
    double area() const noexcept {return (high[0]-low[0])*(high[1]-low[1]);}
    bool operator==(const Bounds &) const = default;
};

// Two UV regions retain the gap between groups of nonzero bilinear taps.
// Each region includes its own filtering halo at the partition boundary.
struct AtlasFootprint {
    std::array<Bounds,2> regions{};
    unsigned count{};
    Bounds bounds() const noexcept {
        if(count<2)return regions.front();
        return {{std::min(regions[0].low[0],regions[1].low[0]),std::min(regions[0].low[1],regions[1].low[1])},
                {std::max(regions[0].high[0],regions[1].high[0]),std::max(regions[0].high[1],regions[1].high[1])}};
    }
};

struct AddressAxis {
    unsigned extent{},mode{},low{},high{};
    auto operator<=>(const AddressAxis &) const = default;

    unsigned address(int coordinate,unsigned physical) const noexcept {
        switch(mode) {
        case 0: return std::min(unsigned(coordinate)&(extent-1),physical-1);
        case 1: return unsigned(std::clamp(coordinate,0,int(std::min(extent,physical)-1)));
        case 2: return std::min(unsigned(std::clamp(coordinate,int(low),int(high))),physical-1);
        default: return std::min((unsigned(coordinate)&low)|high,physical-1);
        }
    }
};

struct Chart {
    std::array<float,4> extrema{}; // min U/V, max U/V
    std::array<AddressAxis,2> axes{};
    auto operator<=>(const Chart &) const = default;
};

inline std::optional<Chart> authored_chart(const std::uint32_t *setup,const UvQuad &uv) noexcept {
    constexpr unsigned textured_fixed_linear=2u|16u|16384u;
    // Alternate source sampling, anisotropic footprints and mip selection
    // require a different footprint. This chart describes only mip 0 and
    // its original four bilinear taps.
    constexpr unsigned continuous_rectangle=4u|262144u; // bounds for point sampling only
    if((setup[0]&textured_fixed_linear)!=textured_fixed_linear ||
       (setup[raster_word::source_flags] && setup[raster_word::source_flags]!=continuous_rectangle) || setup[raster_word::mip_policy])return {};
    Chart chart;
    for(unsigned axis=0;axis<2;++axis) {
        const auto exponent=(setup[15]>>(axis*8))&255u;
        if(exponent>11)return {};
        auto &address=chart.axes[axis];
        address={1u<<exponent,(setup[7]>>(24+axis*2))&3u,setup[18+axis]&65535u,setup[18+axis]>>16};
        if(address.mode==2 && address.low>address.high)return {};
        auto first=uv.front()[axis],last=first;
        for(const auto &point:uv) {
            if(!(point[axis]>=-4096.f && point[axis]<=4096.f))return {};
            first=std::min(first,point[axis]);
            last=std::max(last,point[axis]);
        }
        if(first==last)return {};
        chart.extrema[axis]=first;
        chart.extrema[axis+2]=last;
    }
    return chart;
}

// Uploaded RGBA owns this bit plane for its actual palette, TEXA and AEM
// revision. A chart whose image lease expires cannot reuse another palette's
// support. Only zero vs. nonzero is required for conservative geometry.
class Image {
    static constexpr unsigned chart_limit=256;
    // Fractional UV changes can move a chart's edges while preserving every
    // bilinear tap. Cache the untrimmed texel footprint, not its first crop.
    struct ScanKey {
        std::array<int,2> low{},high{};
        std::array<AddressAxis,2> axes;
        auto operator<=>(const ScanKey &) const = default;
    };
public:
    static std::size_t retention_limit(unsigned width,unsigned height) noexcept {
        if(!width || !height || std::uint64_t(width)*height>(1u<<20))return 0;
        // Include the complete future chart working set and tree links, not
        // just today's bit plane. Required live consumers own excess work.
        return sizeof(Image)+((std::size_t(width)*height+63)/64)*sizeof(std::uint64_t)+
            chart_limit*(sizeof(ScanKey)+sizeof(std::optional<AtlasFootprint>)+4*sizeof(void *));
    }
    bool allocate(unsigned width,unsigned height) {
        charts_.clear();
        nonzero_.clear();
        if(!width || !height || std::uint64_t(width)*height>(1u<<20))return false;
        width_=width;height_=height;
        nonzero_.resize((std::size_t(width)*height+63)/64);
        return true;
    }

    void set_nonzero(std::size_t pixel) noexcept {
        nonzero_[pixel/64]|=std::uint64_t(1)<<(pixel%64);
    }

    std::optional<AtlasFootprint> support(const Chart &chart) const {
        if(nonzero_.empty())return {};
        ScanKey key{{},{},chart.axes};
        for(unsigned axis=0;axis<2;++axis) {
            key.low[axis]=int(std::floor(chart.extrema[axis]-.5f))-1;
            key.high[axis]=int(std::floor(chart.extrema[axis+2]-.5f))+1;
        }
        std::optional<AtlasFootprint> taps;
        if(const auto prior=charts_.find(key);prior!=charts_.end())taps=prior->second;
        else {
            taps=scan(key);
            if(charts_.size()<chart_limit)charts_.emplace(key,taps);
        }
        if(!taps)return {};
        AtlasFootprint result;
        for(unsigned i=0;i<taps->count;++i) {
            auto region=taps->regions[i];
            for(unsigned axis=0;axis<2;++axis) {
                region.low[axis]=std::max(double(chart.extrema[axis]),region.low[axis]);
                region.high[axis]=std::min(double(chart.extrema[axis+2]),region.high[axis]);
            }
            if(region.low[0]<=region.high[0] && region.low[1]<=region.high[1])
                result.regions[result.count++]=region;
        }
        return result;
    }

private:
    // Return offsets relative to the first texel. Rows are packed without
    // padding, so the first and last word can also contain a neighboring row.
    std::optional<std::pair<std::size_t,std::size_t>> occupied_edges(
            std::size_t left,std::size_t right) const noexcept {
        const auto head=left/64,tail=right/64;
        const auto bits=[&](std::size_t word) {
            auto value=nonzero_[word];
            if(word==head)value&=UINT64_MAX<<(left%64);
            if(word==tail)value&=UINT64_MAX>>(63-right%64);
            return value;
        };
        auto first=head;
        while(first<=tail && !bits(first))++first;
        if(first>tail)return {};
        auto last=tail;
        while(!bits(last))--last;
        return std::pair{64*first+std::countr_zero(bits(first))-left,
                         64*last+63-std::countl_zero(bits(last))-left};
    }

    // Each run lists representatives and the shift to their final occurrence.
    // GS repeat and region-repeat only inspect the masked low address bits.
    // A shifted occurrence changes neither the physical texel nor its alpha;
    // min/max support therefore needs only the two extreme coordinates.
    struct Run { int begin,end,shift; };
    using Runs=std::array<Run,2>;
    static unsigned repeated_period(const AddressAxis &axis,unsigned n) noexcept {
        if(axis.mode!=0 && axis.mode!=3)return 0;
        const auto mask=axis.mode==0 ? axis.extent-1 : axis.low;
        if(mask>=n-1)return 0;
        const auto p=std::bit_ceil(mask+1);
        return p<n ? p : 0;
    }
    static Runs representatives(int lo,int hi,unsigned period) noexcept {
        const auto n=unsigned(hi-lo+1);
        if(period && period<n) {
            const int shift=int((n-1)&~(period-1)),prefix=int(n)-shift;
            return {{{lo,lo+prefix-1,shift},{lo+prefix,lo+int(period)-1,shift-int(period)}}};
        }
        return {{{lo,hi,0},{0,-1,0}}};
    }

    std::optional<AtlasFootprint> scan(const ScanKey &chart) const {
        const auto &lo=chart.low,&hi=chart.high;
        const int rows=hi[1]-lo[1]+2,middle=lo[1]+rows/2;
        const auto px=repeated_period(chart.axes[0],unsigned(hi[0]-lo[0]+2));
        const auto py=repeated_period(chart.axes[1],unsigned(rows+1)/2);
        if(!px && !py)return scan_grid<false>(chart,{},{});
        return scan_grid<true>(chart,representatives(lo[0],hi[0]+1,px),
                               {representatives(lo[1],middle-1,py),representatives(middle,hi[1]+1,py)});
    }

    template<bool Fold>
    std::optional<AtlasFootprint> scan_grid(const ScanKey &chart,const Runs &xs,
                                             const std::array<Runs,2> &ys) const {
        const auto &low=chart.low,&high=chart.high;
        const int middle=low[1]+(high[1]-low[1]+2)/2;
        auto work=std::uint64_t(high[0]-low[0]+1)*(high[1]-low[1]+1);
        if constexpr(Fold) {
            const auto count=[](const Runs &runs) {
                return unsigned(runs[0].end-runs[0].begin+1+runs[1].end-runs[1].begin+1);
            };
            // Same one-cell halo and budget, charged to the representative grid.
            work=std::uint64_t(count(xs)-1)*(count(ys[0])+count(ys[1])-1);
        }
        if(work>(1u<<20))return {};

        // Keep the one-turn scan's compact spans and inner loop. Only folded
        // charts need to carry each range's final translation through the scan.
        struct Span { int begin,end; unsigned left,right; };
        struct FoldedSpan : Span { int shift; };
        std::vector<std::conditional_t<Fold,FoldedSpan,Span>> spans;
        for(unsigned run=0;run<(Fold ? 2u : 1u);++run) {
            const int begin=Fold ? xs[run].begin : low[0],end=Fold ? xs[run].end : high[0]+1;
            if(begin>end)continue;
            const auto &axis=chart.axes[0];
            const unsigned left=axis.address(begin,width_),right=axis.address(end,width_);
            // Equality with the maximal possible displacement proves all
            // unit steps: repeat may wrap backward; clamp may stall.
            if(((axis.mode==1 || axis.mode==2 || (axis.mode==0 && std::has_single_bit(axis.extent))) &&
                right-left==unsigned(end-begin)) || ((axis.mode==1 || axis.mode==2) && left==right)) {
                if constexpr(Fold)spans.push_back({{begin,end,left,right},xs[run].shift});
                else spans.push_back({begin,end,left,right});
                continue;
            }
            for(int x=begin;x<=end;++x) {
                const unsigned texel=chart.axes[0].address(x,width_);
                if(Fold ? x!=begin : !spans.empty()) {
                    auto &span=spans.back();
                    const bool constant=span.left==span.right && texel==span.right;
                    const bool adjacent=span.right-span.left==unsigned(span.end-span.begin) &&
                        texel==span.right+1;
                    if(constant || adjacent) {
                        span.end=x;span.right=texel;
                        continue;
                    }
                }
                if constexpr(Fold)spans.push_back({{x,x,texel,texel},xs[run].shift});
                else spans.push_back({x,x,texel,texel});
            }
        }

        struct Range { std::array<int,2> first,last; };
        const Range empty{{high[0]+1,high[1]+1},{low[0]-1,low[1]-1}};
        std::array ranges{empty,empty};
        for(unsigned run=0;run<(Fold ? 4u : 1u);++run) {
            const auto &yr=ys[run/2][run%2];
            const int begin=Fold ? yr.begin : low[1],end=Fold ? yr.end : high[1]+1;
            for(int y=begin;y<=end;++y) {
                auto &[first,last]=ranges[Fold ? run/2 : unsigned(y>=middle)];
                const int last_y=Fold ? y+yr.shift : y;
                const auto row=std::size_t(chart.axes[1].address(y,height_))*width_;
                for(const auto &span:spans) {
                    const auto edges=occupied_edges(row+span.left,row+span.right);
                    if(!edges)continue;
                    const int start=span.begin+int(edges->first);
                    int end=span.left==span.right ? span.end : span.begin+int(edges->second);
                    if constexpr(Fold)end+=span.shift;
                    // One nonzero texel supports each bilinear cell which taps it.
                    first[0]=std::min(first[0],std::max(low[0],start-1));
                    last[0]=std::max(last[0],std::min(high[0],end));
                    first[1]=std::min(first[1],std::max(low[1],y-1));
                    last[1]=std::max(last[1],std::min(high[1],last_y));
                }
            }
        }
        AtlasFootprint result;
        for(const auto &[first,last]:ranges) {
            if(first[0]>last[0])continue;
            result.regions[result.count++]={{double(first[0]),double(first[1])},
                                            {double(last[0]+2),double(last[1]+2)}};
        }
        return result;
    }

    unsigned width_{},height_{};
    std::vector<std::uint64_t> nonzero_;
    mutable std::map<ScanKey,std::optional<AtlasFootprint>> charts_;
};

} // namespace ps2::renderer::gpu::hw::alpha_support
