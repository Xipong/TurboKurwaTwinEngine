#pragma once

#include "ps2/camera_projection.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace ps2::camera_projection {

// GS 12.4 coordinates, kept signed and unclamped during early traversal.
struct Bounds16 {
    std::int32_t xmin=std::numeric_limits<std::int32_t>::max(),xmax=std::numeric_limits<std::int32_t>::min();
    std::int32_t ymin=std::numeric_limits<std::int32_t>::max(),ymax=std::numeric_limits<std::int32_t>::min();

    constexpr void include(std::int32_t x,std::int32_t y) noexcept {
        xmin=std::min(xmin,x);xmax=std::max(xmax,x);
        ymin=std::min(ymin,y);ymax=std::max(ymax,y);
    }
};

// A source camera supplies the raster and any extra guard band admitted
// before clipping. Use the same edges when widening the camera planes.
struct SceneAperture {
    int logical_width,logical_height,source_origin_x16,source_origin_y16;
    int side_apron,vertical_apron_numerator,vertical_apron_denominator;

    // Retain fractional 1/64-pixel positions until the final comparison.
    constexpr double x64(std::int32_t x16,float scale=wide_x_scale) const noexcept {
        return project_x((double(x16)-source_origin_x16)*4,logical_width*64.,scale);
    }

    constexpr bool horizontal(std::int32_t left,std::int32_t right,bool inclusive_left=false,
                              float scale=wide_x_scale) const noexcept {
        if(left>right)return false;
        const auto end=x64(right,scale);
        return (inclusive_left ? end>=0 : end>0) && x64(left,scale)<logical_width*64.;
    }

    // An isolated point on a plane is inside. A span merely touching that
    // plane from outside has no coverage.
    constexpr bool overlaps(const Bounds16 &box) const noexcept {
        const auto crosses=[](std::int32_t lo,std::int32_t hi,int first,int extent) {
            const auto last=std::int64_t{first}+std::int64_t{extent}*16;
            return lo==hi ? lo>=first && lo<=last : lo<hi && hi>first && lo<last;
        };
        return crosses(box.xmin,box.xmax,source_origin_x16,logical_width) &&
               crosses(box.ymin,box.ymax,source_origin_y16,logical_height);
    }

    constexpr bool overlaps_apron(const Bounds16 &box,float scale) const noexcept {
        const auto apron=std::int64_t{vertical_apron_numerator}*16;
        const auto top=(std::int64_t{box.ymin}-source_origin_y16)*vertical_apron_denominator;
        const auto bottom=(std::int64_t{box.ymax}-source_origin_y16)*vertical_apron_denominator;
        return box.xmin<=box.xmax && x64(box.xmax,scale)>-64.*side_apron &&
               x64(box.xmin,scale)<(double(logical_width)+side_apron)*64 &&
               box.ymin<=box.ymax && bottom>-apron &&
               top<std::int64_t{logical_height}*16*vertical_apron_denominator+apron;
    }

    using Normal=std::array<double,3>;
    static Normal unit(Normal n) noexcept {
        const auto length=std::hypot(n[0],n[1],n[2]);
        if(length>0)for(auto &value:n)value/=length;
        return n;
    }

    // The difference between symmetric unit side normals is horizontal.
    Normal widened_side(const Normal &side,const Normal &opposite,float scale) const noexcept {
        const double mix=(1.-double(scale)*logical_width/(logical_width+2.*side_apron))*.5;
        Normal n;
        for(unsigned i=0;i<3;++i)n[i]=(1.-mix)*side[i]+mix*opposite[i];
        return unit(n);
    }
    Normal widened_bottom(const Normal &bottom,const Normal &depth,double original_length) const noexcept {
        const double shift=double(vertical_apron_numerator)/(vertical_apron_denominator*original_length);
        Normal n;
        for(unsigned i=0;i<3;++i)n[i]=bottom[i]+shift*depth[i];
        return unit(n);
    }
};
} // namespace ps2::camera_projection
