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

    std::optional<AtlasFootprint> scan(const ScanKey &chart) const {
        // Include neighboring cells at the authored UV boundary and carry a
        // further half-texel halo into the projected chart. Any uncertainty
        // at a texel center enlarges raster support.
        const auto &low=chart.low,&high=chart.high;
        if(std::uint64_t(high[0]-low[0]+1)*(high[1]-low[1]+1)>(1u<<20))return {};
        // Along a chart, adjacent taps normally address adjacent texels. Split
        // at wrap/mask discontinuities and collapse repeated clamp-edge taps.
        struct Span { int begin,end; unsigned left,right; };
        std::vector<Span> spans;
        for(int x=low[0];x<=high[0]+1;++x) {
            const unsigned texel=chart.axes[0].address(x,width_);
            if(!spans.empty()) {
                auto &span=spans.back();
                const bool constant=span.left==span.right && texel==span.right;
                const bool adjacent=span.right-span.left==unsigned(span.end-span.begin) &&
                    texel==span.right+1;
                if(constant || adjacent) {
                    span.end=x;span.right=texel;
                    continue;
                }
            }
            spans.push_back({x,x,texel,texel});
        }

        struct Range { std::array<int,2> first,last; };
        const Range empty{{high[0]+1,high[1]+1},{low[0]-1,low[1]-1}};
        std::array ranges{empty,empty};
        const int middle=low[1]+(high[1]-low[1]+2)/2;
        for(int y=low[1];y<=high[1]+1;++y) {
            auto &[first,last]=ranges[y>=middle];
            const auto row=std::size_t(chart.axes[1].address(y,height_))*width_;
            for(const auto &span:spans) {
                const auto edges=occupied_edges(row+span.left,row+span.right);
                if(!edges)continue;
                const int start=span.begin+int(edges->first);
                const int end=span.left==span.right ? span.end : span.begin+int(edges->second);
                // One nonzero texel supports each bilinear cell which taps it.
                first[0]=std::min(first[0],std::max(low[0],start-1));
                last[0]=std::max(last[0],std::min(high[0],end));
                first[1]=std::min(first[1],std::max(low[1],y-1));
                last[1]=std::max(last[1],std::min(high[1],y));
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
