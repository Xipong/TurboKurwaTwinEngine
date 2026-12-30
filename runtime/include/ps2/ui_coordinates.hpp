#pragma once

#include "ps2/camera_projection.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>

// A 1080-high, aspect-responsive logical canvas. Drawable pixels and
// source pixels are converted only at the edges of this coordinate space.
namespace ps2::ui_geometry {
inline constexpr double reference_height = 1080.0;
struct Point { double x{}, y{}; };
struct RectD {
    double left{}, top{}, right{}, bottom{}; // half-open logical units
    bool operator==(const RectD &) const = default;
};
enum class Edge { start, center, end };
// Translate a complete group in one coordinate space. An edge inset points
// inward; a center inset is a signed offset from the center.
constexpr double dock_offset(double first, double last, double edge_first, double edge_last,
                             Edge dock, double inset = 0) noexcept {
    if (dock == Edge::start) return edge_first + inset - first;
    if (dock == Edge::end) return edge_last - inset - last;
    return ((edge_first - first) + (edge_last - last)) * 0.5 + inset;
}
// Capture client and drawable dimensions together. SDL events use client
// units; rendering uses drawable pixels. A DPI transition can change either.
struct DisplayMetrics {
    int client_width{}, client_height{}, drawable_width{}, drawable_height{};
    std::uint64_t revision{};
    bool operator==(const DisplayMetrics &) const = default;
};
struct CanvasSpace {
    double width{}, height{};
    DisplayMetrics display{};
    bool operator==(const CanvasSpace &) const = default;
};
constexpr bool valid(DisplayMetrics d) noexcept {
    return d.revision && d.client_width>0 && d.client_height>0 &&
        d.drawable_width>0 && d.drawable_height>0 &&
        d.client_width<=32768 && d.client_height<=32768 &&
        d.drawable_width<=32768 && d.drawable_height<=32768;
}
constexpr CanvasSpace make_canvas(DisplayMetrics d) noexcept {
    return valid(d) ? CanvasSpace{reference_height*d.drawable_width/d.drawable_height,reference_height,d}
                    : CanvasSpace{};
}
inline bool valid(CanvasSpace s) noexcept {
    if(!valid(s.display) || !std::isfinite(s.width) || !std::isfinite(s.height))return false;
    const auto expected=make_canvas(s.display);
    return s.height==reference_height && s.width==expected.width;
}
inline bool valid(RectD r) noexcept {
    return std::isfinite(r.left) && std::isfinite(r.top) &&
        std::isfinite(r.right) && std::isfinite(r.bottom) &&
        r.left<r.right && r.top<r.bottom;
}
constexpr RectD intersect(RectD a, RectD b) noexcept {
    return {std::max(a.left,b.left),std::max(a.top,b.top),
            std::min(a.right,b.right),std::min(a.bottom,b.bottom)};
}
constexpr RectD canvas_bounds(CanvasSpace s) noexcept {
    return {0,0,s.width,s.height};
}

} // namespace ps2::ui_geometry

namespace ps2::source_geometry {
using ui_geometry::Edge;
using ui_geometry::Point;
using ui_geometry::dock_offset;

struct Rect { // half-open logical pixels
    int left{}, top{}, right{}, bottom{};
    bool operator==(const Rect &) const = default;
};
// All source popup rows use the same half-open chart; a separator can be
// included in the hit rect or left in the pitch without inventing a gap hit.
template<int width, int height>
class RowStack {
    int x,y,hit_width,hit_height,pitch,count;
    constexpr RowStack(int x,int y,int w,int h,int pitch,int count) noexcept
        : x(x),y(y),hit_width(w),hit_height(h),pitch(pitch),count(count) {}
public:
    static constexpr std::optional<RowStack> make(int x,int y,int w,int h,int pitch,int count) noexcept {
        if(x<0 || y<0 || w<=0 || h<=0 || pitch<h || count<=0 ||
           std::int64_t(x)+w>width || std::int64_t(y)+std::int64_t(count-1)*pitch+h>height)return {};
        return RowStack(x,y,w,h,pitch,count);
    }
    constexpr Rect row(int i) const noexcept {
        if(i<0 || i>=count)return {};
        const auto top=y+i*pitch;
        return {x,top,x+hit_width,top+hit_height};
    }
};
struct AxisDock { Edge edge; int inset16{}; };
struct GroupOffset { int dx16{}, dy16{}; };
struct PixelSpan { std::uint32_t left{},width{}; };
struct CanvasSpan { std::uint32_t left{},width{},logical_x{}; };
struct SamplingPhase { std::uint32_t offset{},projection{}; };
// The legacy wide phase can represent only integer projected displacement.
// Fractional shifts use the existing float chart so odd source placements do
// not lose the wide flag or quantize the indexed sampler independently of ink.
constexpr SamplingPhase sampling_phase(float projected_delta,float scale) noexcept {
    if(scale==camera_projection::wide_x_scale && projected_delta>-1048576.f && projected_delta<1048576.f &&
       float(int(projected_delta))==projected_delta)
        return {std::uint32_t(int(projected_delta)*2)|1u,1u};
    return {std::bit_cast<std::uint32_t>(projected_delta),std::bit_cast<std::uint32_t>(scale)};
}
// Shared raster envelope for a moved canvas or destination snapshot. Inputs
// are projected logical endpoints; padding belongs to the consumer's coverage
// rule, and clipping happens only at the final physical surface. A padded
// triangle can have a zero-width projection on one axis. Source rectangles
// and UI images enforce positive logical coverage before requesting a span.
inline std::optional<PixelSpan> projected_span(double lo,double hi,unsigned logical,unsigned physical,
                                              unsigned clip_left,unsigned clip_right,unsigned padding=0) noexcept {
    if(!logical || !physical || physical>32768 || clip_left>=clip_right || clip_right>physical ||
       !std::isfinite(lo) || !std::isfinite(hi) || hi<lo || (!padding && hi==lo) || padding>1)return {};
    const auto left=std::max(double(clip_left),std::floor(lo*physical/logical)-padding);
    const auto right=std::min(double(clip_right),std::ceil(hi*physical/logical)+padding);
    if(!(right>left))return {};
    return PixelSpan{std::uint32_t(left),std::uint32_t(right-left)};
}
// One final source displacement drives every compatible member of a group.
// Canvas origins stay integral; their fractional sample coverage belongs to
// the projection and is reserved before any group is committed.
template<int width>
struct HorizontalPlacement {
    unsigned physical{};
    float scale{};
    int dx{};
    constexpr float projected_delta() const noexcept {return scale*dx;}
    constexpr SamplingPhase phase() const noexcept {return sampling_phase(projected_delta(),scale);}
    bool valid() const noexcept {
        return physical && physical<=32768 && scale>0.f && scale<=1.f && dx>-1048576 && dx<1048576;
    }
    std::optional<CanvasSpan> canvas(int x,unsigned extent) const noexcept {
        if(!valid() || !extent || extent>width || x<-1048576 || x>1048576)return {};
        const auto moved=x+dx;
        const auto lo=camera_projection::project_x(moved,width,scale),hi=camera_projection::project_x(moved+int(extent),width,scale);
        if(lo<0 || hi>width)return {};
        const auto span=projected_span(lo,hi,width,physical,0,physical);
        return span ? std::optional<CanvasSpan>{{span->left,span->width,std::uint32_t(moved)}} : std::nullopt;
    }
    std::optional<PixelSpan> snapshot(double lo,double hi,unsigned padding=1) const noexcept {
        lo+=projected_delta();hi+=projected_delta();
        if(!valid() || !(hi>lo))return {};
        return projected_span(lo,hi,width,physical,0,physical,padding);
    }
};
// Inputs are half-open GS 12.4, relative to XYOFFSET: the union of a complete
// group and the owning viewport (or a lane inside it) in the same coordinates.
// An undocked axis keeps its authored placement and clipping.
constexpr std::optional<GroupOffset> dock_group(Rect bounds, Rect aperture,
    std::optional<AxisDock> horizontal, std::optional<AxisDock> vertical = {}) noexcept {
    const auto axis = [](int first, int last, int lo, int hi, std::optional<AxisDock> dock) -> std::optional<int> {
        if (first >= last || lo >= hi || first < -65535 || last > 65535 || lo < -65535 || hi > 65535) return {};
        if (!dock) return 0;
        if (dock->edge != Edge::center && dock->inset16 < 0) return {};
        const auto delta = dock_offset(first,last,lo,hi,dock->edge,dock->inset16);
        if (delta < lo-first || delta > hi-last) return {};
        return int(delta); // quantize one group displacement, never its separate layers
    };
    const auto x = axis(bounds.left,bounds.right,aperture.left,aperture.right,horizontal);
    const auto y = axis(bounds.top,bounds.bottom,aperture.top,aperture.bottom,vertical);
    if (!x || !y) return {};
    return GroupOffset{*x,*y};
}
struct Viewport {
    double left{}, top{}, width{}, height{}; // same host units as the event
    std::uint64_t revision{}; // resize/DPI/crop/composition invalidates old hits
    bool operator==(const Viewport &) const = default;
};
inline bool valid(Viewport v) noexcept {
    return v.revision && std::isfinite(v.left) && std::isfinite(v.top) &&
        std::isfinite(v.width) && std::isfinite(v.height) && v.width > 0 && v.height > 0 &&
        std::isfinite(v.left + v.width) && std::isfinite(v.top + v.height) &&
        v.left + v.width > v.left && v.top + v.height > v.top;
}
inline bool contains(Rect r, Point p) noexcept {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}
constexpr std::int64_t floor_fixed(double x) noexcept {
    const auto truncated=static_cast<std::int64_t>(x);
    return truncated-(double(truncated)>x);
}
constexpr std::int64_t floor_div(std::int64_t value, std::int64_t divisor) noexcept {
    const auto quotient = value / divisor, remainder = value % divisor;
    return quotient - (remainder < 0);
}
constexpr std::int64_t ceil_div(std::int64_t value, std::int64_t divisor) noexcept {
    const auto quotient = value / divisor, remainder = value % divisor;
    return quotient + (remainder > 0);
}

} // namespace ps2::source_geometry
