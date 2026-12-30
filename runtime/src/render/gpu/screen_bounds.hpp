#pragma once

#include "scene_snapshot_batch.hpp"
#include "native_raster_shape.hpp"
#include "ps2/ui_coordinates.hpp"

namespace ps2::renderer::gpu::hw::raster {

using scene_snapshot_batch::Rect;

// Preserve the arithmetic of each consumer. Early visibility uses the
// authored float edges. Feedback copies accumulate extents in double.
template<class T>
inline std::pair<T,T> primitive_interval(const ScenePrimitive &shape,unsigned axis) noexcept {
    using Kind=ScenePrimitive::Kind;
    switch(shape.kind()) {
    case Kind::triangle: {
        const auto &p=shape.triangle().points;
        const T a=p[0][axis],b=p[1][axis],c=p[2][axis];
        return {std::min({a,b,c}),std::max({a,b,c})};
    }
    case Kind::rectangle: {
        const auto &r=shape.rectangle();
        const T a=r.origin[axis],b=a+T(r.extent[axis]);
        if(!std::isfinite(b))return {b,b};
        return {std::min(a,b),std::max(a,b)};
    }
    case Kind::line: {
        const auto &line=shape.line();
        const T a=line.first[axis],b=line.last[axis];
        return {std::floor(std::min(a,b)-T(.5)),std::ceil(std::max(a,b)+T(1.5))};
    }
    case Kind::point: {
        const auto a=T(shape.point().position[axis]);
        return {a,a+T(1)};
    }
    }
    return {};
}

// Discrete lines and points never extend the world view. Scissor limits
// are inclusive GS cells, while continuum geometry uses open overlap.
inline const char *screen_rejection(const SceneOutput &output,const ScenePrimitive &shape,
                                    std::uint32_t scissor_y) noexcept {
    if(shape.kind()!=ScenePrimitive::Kind::triangle && shape.kind()!=ScenePrimitive::Kind::rectangle)
        return "unsupported primitive";
    const auto [left,right]=primitive_interval<float>(shape,0);
    const auto [top,bottom]=primitive_interval<float>(shape,1);
    if(!std::isfinite(left) || !std::isfinite(right) || !std::isfinite(top) || !std::isfinite(bottom) ||
       !(left<right && top<bottom))return "invalid projected bounds";
    const auto clip_bottom=std::min(output.logical_h,(scissor_y>>16)+1u);
    if(!(output.project_x(right)>0 && output.project_x(left)<output.logical_w &&
         bottom>float(scissor_y&65535u) && top<float(clip_bottom)))return "outside native aperture";
    return nullptr;
}

// Feedback snapshots retain the logical sprite cells before projection
// and one physical pixel on each side afterwards. A rejected request leaves
// the previous destination intact, even when only the second axis misses.
inline bool primitive_destination(const SceneOutput &output,const ScenePrimitive &shape,bool viewport_space,
                                  const std::uint32_t (&sc)[4],std::uint32_t (&dst)[4]) noexcept {
    std::array<std::uint32_t,4> box;
    for(unsigned axis=0;axis<2;++axis) {
        auto [lo,hi]=primitive_interval<double>(shape,axis);
        if(shape.kind()==ScenePrimitive::Kind::rectangle) {
            lo=std::floor(lo);
            hi=std::ceil(hi);
            if(!(hi>lo))return false;
        }
        if(!axis && !viewport_space) {
            lo=camera_projection::project_x(lo,output.logical_w,output.x_scale);
            hi=camera_projection::project_x(hi,output.logical_w,output.x_scale);
        }
        const auto logical=axis ? output.logical_h : output.logical_w;
        const auto physical=axis ? output.height : output.width;
        const auto span=source_geometry::projected_span(lo,hi,logical,physical,sc[axis],sc[axis]+sc[axis+2],1);
        if(!span)return false;
        box[axis]=span->left;
        box[axis+2]=span->width;
    }
    std::copy(box.begin(),box.end(),dst);
    return true;
}


// Screen translations round in binary32 before scaling to physical pixels.
inline Rect clip_bounds(Rect scissor,const std::array<float,2> &lo,const std::array<float,2> &hi,
        std::array<double,2> scale,double pad,bool *clipped=nullptr,float dx=0) noexcept {
    std::array box{scissor.x,scissor.y,scissor.w,scissor.h};
    for(unsigned axis=0;axis<2;++axis) {
        const float shift=axis ? 0.f : dx;
        const auto left=std::floor((lo[axis]+shift)*scale[axis])-pad;
        const auto right=std::ceil((hi[axis]+shift)*scale[axis])+pad;
        const auto first=std::max(double(box[axis]),left);
        const auto end=std::min(double(box[axis])+box[axis+2],right);
        if(end<=first)return {};
        if(clipped && (first!=left || end!=right))*clipped=true;
        box[axis]=static_cast<std::uint32_t>(first);
        box[axis+2]=static_cast<std::uint32_t>(end-first);
    }
    return {box[0],box[1],box[2],box[3]};
}

// Source copies, damage repair and sampled effects all rasterize the
// projected unit-W vertices. Scale their extrema once, retaining a physical
// pixel for transform and raster rounding on each side.
struct ScreenExtent {
    std::array<float,2> lo,hi;
    bool finite=true;

    explicit ScreenExtent(const auto &vertices) noexcept {
        if(vertices.empty()) {finite=false;return;}
        lo=hi={vertices.front().x,vertices.front().y};
        for(const auto &v:vertices) {
            if(!std::isfinite(v.x) || !std::isfinite(v.y)) {
                finite=false;
                break;
            }
            lo[0]=std::min(lo[0],v.x);
            lo[1]=std::min(lo[1],v.y);
            hi[0]=std::max(hi[0],v.x);
            hi[1]=std::max(hi[1],v.y);
        }
    }

    bool inside(unsigned width,unsigned height) const noexcept {
        return finite && lo[0]>=0 && lo[1]>=0 && double(hi[0])<=width && double(hi[1])<=height;
    }

    scene_snapshot_batch::Rect clip(scene_snapshot_batch::Rect scissor,std::array<double,2> scale,
                                    bool *clipped=nullptr,float dx=0) const noexcept {
        if(!finite)return scissor;
        return clip_bounds(scissor,lo,hi,scale,scene_snapshot_batch::raster_pad,clipped,dx);
    }
};

// The rectangle axes have already been checked. A separating triangle
// edge must exclude the scissor even after the physical raster pad.
template<class Vertex>
bool outside_triangle_edges(std::span<Vertex,3> v,Rect scissor,std::array<double,2> scale) noexcept {
    const auto cross=[](const Vertex &a,const Vertex &b,double x,double y) {
        return (double(b.x)-a.x)*(y-a.y) - (double(b.y)-a.y)*(x-a.x);
    };
    const auto winding=cross(v[0],v[1],v[2].x,v[2].y);
    if(winding==0)return false;
    constexpr auto pad=scene_snapshot_batch::raster_pad;
    const double left=(double(scissor.x)-pad)/scale[0],right=(double(scissor.x)+scissor.w+pad)/scale[0];
    const double top=(double(scissor.y)-pad)/scale[1],bottom=(double(scissor.y)+scissor.h+pad)/scale[1];
    for (unsigned i = 0; i < 3; ++i) {
        const auto &a = v[i], &z = v[(i+1)%3];
        const double x = ((z.y > a.y) == (winding > 0)) ? left : right;
        const double y = ((z.x > a.x) == (winding > 0)) ? bottom : top;
        const auto farthest = cross(a,z,x,y);
        if(winding>0 ? farthest<0 : farthest>0)return true;
    }
    return false;
}

inline scene_snapshot_batch::Rect sampled_screen_bounds(const auto &vertices,
        scene_snapshot_batch::Rect scissor,unsigned width,unsigned height,unsigned logical_w,unsigned logical_h) noexcept {
    if(vertices.empty() || !scissor.area())return {};
    if(!logical_w || !logical_h)return scissor;
    return ScreenExtent(vertices).clip(scissor,{double(width)/logical_w,double(height)/logical_h});
}

// Projected cells can have fractional edges even when their source XY
// are integers. Snap the four edges once per quad, after projection.
inline unsigned projected_sample_start(float edge,unsigned pixels,unsigned logical) {
    return unsigned(std::clamp(std::ceil(double(edge)*pixels/logical-.5),0.,double(pixels)));
}

template<class Vertex>
bool snap_screen_cell(std::span<Vertex,6> quad,unsigned width,unsigned height,unsigned logical_w,unsigned logical_h) {
    const auto edge=[](float at,unsigned pixels,unsigned logical) {
        return float(double(projected_sample_start(at,pixels,logical))*logical/pixels);
    };
    const float x0=edge(quad[0].x,width,logical_w),x1=edge(quad[4].x,width,logical_w);
    const float y0=edge(quad[0].y,height,logical_h),y1=edge(quad[4].y,height,logical_h);
    quad[0].x=quad[2].x=quad[5].x=x0;
    quad[1].x=quad[3].x=quad[4].x=x1;
    quad[0].y=quad[1].y=quad[3].y=y0;
    quad[2].y=quad[4].y=quad[5].y=y1;
    return x0!=x1 && y0!=y1;
}

template<class Vertex>
void snap_screen_cells(std::span<Vertex> cells,unsigned width,unsigned height,unsigned logical_w,unsigned logical_h) {
    for(;!cells.empty();cells=cells.subspan(6))
        snap_screen_cell(cells.template first<6>(),width,height,logical_w,logical_h);
}

} // namespace ps2::renderer::gpu::hw::raster
