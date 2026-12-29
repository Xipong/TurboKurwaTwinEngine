#pragma once

#include "ps2/camera_projection.hpp"
#include "ps2/clip_transform.hpp"
#include "ps2/fpu.hpp"
#include "ps2/primitive_topology.hpp"
#include "screen_bounds.hpp"

#include <bit>
#include <cfenv>
#include <cstring>
#include <optional>

namespace ps2::renderer::gpu::hw::raster {

using scene_source::ClipTransform;
using scene_source::Matrix;
using scene_source::Vector;
using Bounds = std::array<Vector,2>;
inline constexpr Matrix identity_matrix{{{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,0,1}}};

// Cache only matrix products that agree with the shader's precise operations.
class RigidTriangleChart {
    Matrix camera_{},local_{},chart_{};
    bool initialized_{},admitted_{},anchor_only_{};
    static bool ordinary(const Matrix &matrix,bool identity_product=false) {
        for(const auto &column:matrix)for(const auto value:column) {
            const auto magnitude=std::bit_cast<std::uint32_t>(value)&0x7fffffffu;
            if(!magnitude)continue;
            if(identity_product) {
                if(magnitude<0x00800000u || magnitude>=0x7f800000u)return false;
            } else if(magnitude<0x30800000u || magnitude>0x4e800000u)return false;
        }
        return true;
    }
public:
    const Matrix *sample(const Matrix &camera,const Matrix &local,bool anchor_only=false) {
        if(!initialized_ || anchor_only_!=anchor_only || std::memcmp(&camera,&camera_,sizeof(camera)) ||
           std::memcmp(&local,&local_,sizeof(local))) {
            initialized_=true;camera_=camera;local_=local;anchor_only_=anchor_only;
            // With nonzero operands between 2^-30 and 2^30, every product
            // and intermediate sum is normal or zero. The smallest quantum
            // of the rounded products is 2^-83. Device denorm modes agree.
            // Identity locals retain even very small normal camera rotations.
            const bool identity_product=local==identity_matrix;
            admitted_=std::fegetround()==FE_TONEAREST && ordinary(camera,identity_product) &&
                (identity_product || ordinary(local));
            // Billboard axes are already in view space. Transform only the
            // anchor, not the three authored axes.
            if(anchor_only)chart_=local;
            if(admitted_) {
                const ClipTransform transform(camera);
                for(unsigned col=anchor_only ? 3u : 0u;col<4;++col)
                    chart_[col]=transform.multiply_first(local[col]);
            }
        }
        return admitted_ ? &chart_ : nullptr;
    }
};

inline bool bounded(const Vector &v) {
    return std::ranges::all_of(v,[](float n) {return std::abs(n)<=0x1p24f;});
}

// XY offsets are unsigned GS subpixels. The aperture acts in logical pixels
// before mapping the result into the physical attachment.
struct Viewport {
    std::array<float,2> logical,physical,offset16;
    float x_scale;

    bool valid() const {
        const auto extent=[](float n) {return n>=1 && n<=16384;};
        return std::ranges::all_of(logical,extent) && std::ranges::all_of(physical,extent) &&
            x_scale>0 && x_scale<=2 && std::abs(offset16[0])<=0x1p24f && std::abs(offset16[1])<=0x1p24f;
    }
    float project_x(float x) const {
        return x_scale==1.f ? x : float(camera_projection::project_x(x,logical[0],x_scale));
    }
    Rect clamp(Rect box,const std::array<float,2> &lo,const std::array<float,2> &hi) const {
        return clip_bounds(box,lo,hi,{double(physical[0])/logical[0],double(physical[1])/logical[1]},3);
    }
};

inline Rect snapped_bounds(Rect box,const Viewport &vp,std::span<const Vector> corners) {
    std::array<float,2> lo{INFINITY,INFINITY},hi{-INFINITY,-INFINITY};
    for(const auto &corner:corners) {
        if(!scene_source::finite(corner)) return box;
        for(unsigned axis=0;axis<2;++axis) {
            const auto fixed=fp::to_fixed(std::bit_cast<std::uint32_t>(corner[axis]),4)&65535u;
            float value=(float(fixed)-vp.offset16[axis])/16.f;
            if(axis==0 && vp.x_scale!=1.f) {
                const float center=vp.logical[0]*0.5f;
                value=std::fma(value-center,vp.x_scale,center);
            }
            lo[axis]=std::min(lo[axis],value);hi[axis]=std::max(hi[axis],value);
        }
    }
    return vp.clamp(box,lo,hi);
}

// A billboard uses view-space axes and a world-space anchor.
struct FieldTransform {
    const Matrix &model,&view,&projection;
    const Matrix *billboard{};

    static bool coefficients_bounded(const Matrix &m) {
        for(const auto &column:m) for(float n:column) if(!(std::abs(n)<=0x1p16f)) return false;
        return true;
    }
    bool valid() const {
        return coefficients_bounded(model) && coefficients_bounded(view) && coefficients_bounded(projection) &&
            (!billboard || coefficients_bounded(*billboard));
    }
    bool axis_aligned() const {
        const auto affine=[](const Matrix &m) {
            return m[0][1]==0 && m[0][2]==0 && m[0][3]==0 && m[1][0]==0 && m[1][2]==0 &&
                   m[1][3]==0 && m[2][3]==0 && m[3][3]==1;
        };
        if(!valid() || !affine(model) || !affine(projection)) return false;
        if(!billboard) return affine(view);
        return affine(*billboard) && view[0][3]==0 && view[1][3]==0 && view[2][3]==0 && view[3][3]==1;
    }
};

enum class BoundsUse { raster, visibility_test };

inline Rect sample_bounds(Rect box,const Viewport &vp,const Bounds &bounds,const FieldTransform &field,
                          BoundsUse use=BoundsUse::raster) {
    const ClipTransform model(field.model),view(field.view),projection(field.projection);
    auto basis=view, magnitude_basis=view;
    if(field.billboard) {
        auto axes=*field.billboard;
        axes[3]=view.multiply((*field.billboard)[3]);
        basis=ClipTransform(axes);
        axes[3]=view.magnitude((*field.billboard)[3]);
        magnitude_basis=ClipTransform(axes);
    }
    std::array<float,2> lo{INFINITY,INFINITY},hi{-INFINITY,-INFINITY};
    // Flat field quads have only four distinct AABB corners.
    const auto corners=bounds[0][2]==bounds[1][2] ? 4u : 8u;
    for (unsigned corner=0;corner<corners;++corner) {
        Vector local{};
        for (unsigned axis=0;axis<3;++axis) local[axis]=bounds[(corner>>axis)&1u][axis];
        local[3]=1;
        const auto p=projection.multiply(basis.multiply(model.multiply(local)));
        if (!scene_source::finite(p) || p[3]<=0.f) return box; // near crossing: GPU owns clipping
        Vector error{};
        // An emptiness query can stop at any covered corner. Snapshots and
        // repair need the full conservative projected interval.
        if (use==BoundsUse::visibility_test && !corner) {
            const float x=vp.project_x(p[0]/p[3]-vp.offset16[0]/16.f);
            const float y=p[1]/p[3]-vp.offset16[1]/16.f;
            const auto px=double(x)*vp.physical[0]/vp.logical[0];
            const auto py=double(y)*vp.physical[1]/vp.logical[1];
            if (px>=box.x && px<double(box.x)+box.w && py>=box.y && py<double(box.y)+box.h)
                return box;
        }
        // Bound either matrix grouping used by the CPU and shader, as in
        // indirect_visible. A cancellation or a near-plane crossing keeps the draw.
        const auto clip_bound=projection.magnitude(magnitude_basis.magnitude(model.magnitude(local)));
        for (unsigned axis=0;axis<4;++axis) error[axis]=clip_bound[axis]*0x1p-12f+1.e-6f;
        if (!scene_source::finite(error) || !(p[3]>2.f*error[3])) return box;
        for (unsigned axis=0;axis<2;++axis) {
            const float projected=p[axis]/p[3];
            float value=(projected*16.f-vp.offset16[axis])/16.f;
            if (!axis) value=vp.project_x(value);
            const float quotient=(error[axis]+std::abs(projected)*error[3])/(p[3]-error[3]);
            const float aperture=axis ? 1.f : vp.x_scale;
            // The shader snaps to 1/16 logical pixel before applying the aperture.
            const float padding=(quotient+1.f/16.f)*aperture+0x1p-16f*(std::abs(value)+vp.logical[axis]);
            if (!std::isfinite(value) || !std::isfinite(padding)) return box;
            lo[axis]=std::min(lo[axis],value-padding); hi[axis]=std::max(hi[axis],value+padding);
        }
    }
    return vp.clamp(box,lo,hi);
}

struct ModelTransform {
    const Matrix &model,&camera;
    Vector clip;
    bool check_clip,check_winding;

    bool valid() const {
        return bounded(clip) && std::ranges::all_of(camera,bounded) && std::ranges::all_of(model,bounded);
    }
};

// The ordinary model vertex program composes its camera and object transform.
// Its fixed-point XY chart depends only on those uniforms and the geometry.
// Snapshot sampling is pixel-local, so a conservative raster box covers
// both previous attachments without changing their ordered update.
class Projection {
    struct Interval {
        double center{},error{};
        double low() const {return center-error;}
        double high() const {return center+error;}
    };
    using Corner=std::array<Interval,3>; // GS X/Y and positive homogeneous W
    std::array<std::array<double,4>,3> chart_{},magnitude_{};
    std::array<float,4> clip_{};
    bool check_clip_{},check_winding_{};
    // Strip and fan primitives reuse two source corners. Retain even failed
    // projections, so a pole/clip boundary does not cause repeated work.
    struct Sample {
        std::optional<Corner> point;
        int clip{};
    };
    std::array<Sample,3> corners_{};
    unsigned next_triangle_{};

    // Covers f32 dot-product composition, division and contraction over the
    // bounded chart, including hardware which flushes subnormal intermediates.
    static double margin(double magnitude) {return magnitude*0x1p-16+0x1p-20;}
    static Interval difference(Interval a,Interval b) {
        const auto error=a.error+b.error;
        return {a.center-b.center,error+margin(std::abs(a.center)+std::abs(b.center)+error)};
    }
    static Interval product(Interval a,Interval b) {
        const auto error=std::abs(a.center)*b.error+std::abs(b.center)*a.error+a.error*b.error;
        return {a.center*b.center,error+margin(std::abs(a.center*b.center)+error)};
    }

    template<bool envelope>
    std::optional<Corner> project_gs_interval(const Vector &position,
            const Vector &upper) const {
        std::array<double,4> point{position[0],position[1],position[2],1},radius{};
        for (unsigned col=0;col<3;++col) {
            if (!(std::abs(point[col])<=0x1p24))return {};
            if constexpr(envelope) {
                if (!(std::abs(upper[col])<=0x1p24 && position[col]<=upper[col]))return {};
                radius[col]=(double(upper[col])-point[col])*.5;
                point[col]+=radius[col];
            }
        }
        Corner result;
        for (unsigned row=0;row<3;++row) {
            double value=0,magnitude=0,spread=0;
            for (unsigned col=0;col<4;++col) {
                value+=chart_[row][col]*point[col];
                magnitude+=magnitude_[row][col]*(std::abs(point[col])+radius[col]);
                if constexpr(envelope)spread+=std::abs(chart_[row][col])*radius[col];
            }
            result[row]={value,spread+margin(magnitude)};
        }
        const auto w=result[2];
        if (w.low()<=0x1p-20) return {};
        for (unsigned axis=0;axis<2;++axis) {
            const auto v=result[axis];
            const auto center=v.center/w.center;
            const auto error=(v.error+std::abs(center)*w.error)/w.low();
            result[axis]={center,error+margin(std::abs(center)+error)};
        }
        return result;
    }

    std::optional<Corner> project_gs(const Vector &position) const {
        return project_gs_interval<false>(position,position);
    }

    static bool unwrapped(const Corner &corner) {
        return corner[0].low()>=0 && corner[0].high()<4096 &&
               corner[1].low()>=0 && corner[1].high()<4096;
    }

    template<bool envelope>
    std::optional<Corner> project(const Vector &position,
            const Vector &upper) const {
        auto result=project_gs_interval<envelope>(position,upper);
        // Raster coordinates wrap at the edge of the GS 12.4 chart.
        if (result && !unwrapped(*result)) return {};
        return result;
    }

    std::optional<Corner> project(const Vector &position) const {
        return project<false>(position,position);
    }

    // Some programs reject the entire triangle when a corner fails their
    // clip test. If CPU intervals straddle a threshold at any corner, the
    // ordinary full-bounds path covers even a mixed rejected vertex.
    int inside(const Corner &corner) const {
        const std::array tests{product(difference(corner[0],{2048,0}),{clip_[0],0}),
            product(difference(corner[1],{2048,0}),{clip_[1],0}),difference({clip_[2],0},corner[2])};
        const auto limit=std::abs(clip_[3]);
        bool uncertain=false;
        for (const auto &test:tests) {
            if (test.low()>limit || test.high()<-limit) return -1;
            uncertain|=test.high()>=limit || test.low()<=-limit;
        }
        return uncertain ? 0 : 1;
    }

    Sample sample(const Vector &local) const {
        auto point=project(local);
        return {point,check_clip_ && point ? inside(*point) : 1};
    }

    template<bool line=false>
    static Rect raster_box(Rect full,
            const Viewport &vp,const auto &...corner) {
        std::array<float,2> lo,hi;
        for (unsigned axis=0;axis<2;++axis) {
            // Fixed-point GS positions can truncate down by one subpixel.
            const auto bias=double(vp.offset16[axis])/16;
            const double low=std::min({corner[axis].low()...})-bias-1.0/16;
            const double high=std::max({corner[axis].high()...})-bias;
            // world_discrete_vertex expands the snapped endpoints in logical
            // coordinates before applying the widescreen aperture.
            lo[axis]=float(line ? std::floor(low)-1 : low);
            hi[axis]=float(line ? std::ceil(high)+2 : high);
        }
        const auto center=vp.logical[0]*0.5f;
        lo[0]=std::fma(lo[0]-center,vp.x_scale,center);
        hi[0]=std::fma(hi[0]-center,vp.x_scale,center);
        return vp.clamp(full,lo,hi);
    }

public:
    struct Primitive {
        scene_snapshot_batch::Footprint footprint{};
        std::array<unsigned,3> indices{};
    };

    // Reject only if every possible local position fails the W test, or
    // every line has a rejected endpoint or misses the physical scissor.
    static bool outside_model_clip(const Bounds &bounds,const ModelTransform &model,Rect full,
            const Viewport &vp,std::span<const Vector> endpoints={},bool strip=false) {
        if (!model.check_clip || !bounded(bounds[0]) || !bounded(bounds[1])) return false;
        // Most rigid strips share the camera chart directly. Identity
        // columns contribute exactly one term to both interval sums.
        const bool identity=model.model==identity_matrix;
        double low=0,high=0,magnitude=0;
        for (unsigned col=0;col<4;++col) {
            double coefficient=0,absolute=0;
            if(identity) {
                coefficient=model.camera[col][3];absolute=std::abs(coefficient);
            } else for (unsigned i=0;i<4;++i) {
                const auto term=double(model.camera[i][3])*model.model[col][i];
                coefficient+=term;absolute+=std::abs(term);
            }
            // world_unskinned_clip always uses 1 for the local W coordinate.
            const double a=col==3 ? 1.0 : bounds[0][col],b=col==3 ? 1.0 : bounds[1][col];
            low+=std::min(coefficient*a,coefficient*b);
            high+=std::max(coefficient*a,coefficient*b);
            magnitude+=absolute*std::max(std::abs(a),std::abs(b));
        }
        const double origin=model.clip[2],limit=std::abs(model.clip[3]);
        // Cover both f32 dot products and the shader's rounded subtraction.
        const auto error=margin(magnitude+std::abs(origin));
        if (origin-high>limit+error || origin-low < -limit-error) return true;

        // The clip test uses projected endpoints before converting XY to wrapped
        // 12.4 raster coordinates. One rejected endpoint suppresses the entire
        // expanded line. A strip shares its preceding endpoint at each step.
        if(endpoints.size()<2 || (!strip && (endpoints.size()&1)))return false;
        const Projection projection(model);
        const bool viewport=vp.valid();
        const auto rejected=[&](const auto &corner) { return corner && projection.inside(*corner)<0; };
        std::optional<Corner> first;
        for (std::size_t i=0;i+1<endpoints.size();i+=strip ? 1u : 2u) {
            if (!strip || !i) first=projection.project_gs(endpoints[i]);
            auto second=projection.project_gs(endpoints[i+1]);
            if (!rejected(first) && !rejected(second)) {
                if (!viewport || !first || !second || !unwrapped(*first) || !unwrapped(*second) ||
                    raster_box<true>(full,vp,*first,*second).area()) return false;
            }
            first=second;
        }
        return true;
    }
    // A clipped rigid triangle is visible only if all three corners pass the
    // original clip test. When that test implies positive W and unwrapped
    // GS coordinates, each scissor edge is a plane in local space. This
    // also works for a mesh whose *box* crosses W=0.
    static bool outside_clipped_scissor(const Matrix &chart,const Vector &clip,
            Rect scissor,const Viewport &vp,const Bounds &bounds) {
        const double limit=std::abs(clip[3]);
        if (!bounded(clip) || !(clip[2]-limit>margin(std::abs(clip[2])+limit)) ||
            !bounded(bounds[0]) || !bounded(bounds[1]) ||
            vp.x_scale<0.0625f || std::abs(vp.offset16[0])>65535 || std::abs(vp.offset16[1])>65535)
            return false;
        const std::array<double,2> begin{double(scissor.x),double(scissor.y)};
        const std::array<double,2> end{begin[0]+scissor.w,begin[1]+scissor.h};
        for (unsigned axis=0;axis<2;++axis) {
            // The accepted raw quotient is strictly inside [0,4096), even
            // allowing for f32 rounding in (quotient - 2048) * clip[axis].
            const double scale=std::abs(clip[axis]);
            if (!(scale>=0x1p-16 && scale*2047.75>limit))continue;
            const double logical=vp.logical[axis],physical=vp.physical[axis];
            const double aperture=axis ? 1.0 : vp.x_scale,center=axis ? 0.0 : logical*0.5;
            for (const int side : {1,-1}) {
                // Expand before undoing the viewport, aperture and GS 12.4
                // conversion. Keep the same raster margin as raster_box.
                const double pixel=side==1 ? begin[axis]-4 : end[axis]+4;
                const double edge=(pixel*logical/physical-center)/aperture+center+
                    double(vp.offset16[axis])/16-side*0.25;
                double upper=0,magnitude=0;
                for (unsigned col=0;col<4;++col) {
                    const double a=col==3 ? 1.0 : bounds[0][col],b=col==3 ? 1.0 : bounds[1][col];
                    const double weighted_w=edge*chart[col][3];
                    const double coefficient=side*(chart[col][axis]-weighted_w);
                    upper+=std::max(coefficient*a,coefficient*b);
                    magnitude+=(std::abs(chart[col][axis])+std::abs(weighted_w))*std::max(std::abs(a),std::abs(b));
                }
                // Cover the shader's separate rounded dot products and
                // multiplication by reciprocal W, including cancellation.
                if (upper < -margin(magnitude))return true;
            }
        }
        return false;
    }

    explicit Projection(const Matrix &sampled_chart) {
        // The shader receives these precise coefficients from the pose buffer.
        constexpr std::array rows{0u,1u,3u};
        for(unsigned row=0;row<3;++row)for(unsigned col=0;col<4;++col) {
            chart_[row][col]=sampled_chart[col][rows[row]];
            magnitude_[row][col]=std::abs(chart_[row][col]);
        }
    }
    explicit Projection(const ModelTransform &model)
        :clip_(model.clip),check_clip_(model.check_clip),check_winding_(model.check_winding) {
        constexpr std::array rows{0u,1u,3u};
        for (unsigned row=0;row<3;++row) for (unsigned col=0;col<4;++col)
            for (unsigned i=0;i<4;++i) {
                const auto term=double(model.camera[i][rows[row]])*model.model[col][i];
                chart_[row][col]+=term;
                magnitude_[row][col]+=std::abs(term);
            }
    }
    explicit Projection(const FieldTransform &field) {
        constexpr std::array rows{0u,1u,3u};
        const auto *billboard=field.billboard;
        std::array<std::array<double,4>,3> view{},magnitude{};
        // Form the billboard anchor once for all projection rows.
        for (unsigned col=0;col<4;++col) for (unsigned i=0;i<4;++i) {
            double coefficient=billboard ? (*billboard)[col][i] : field.view[col][i];
            double bound=std::abs(coefficient);
            if (billboard && col==3) {
                coefficient=bound=0;
                for (unsigned k=0;k<4;++k) {
                    const auto term=double(field.view[k][i])*(*billboard)[3][k];
                    coefficient+=term;bound+=std::abs(term);
                }
            }
            for (unsigned row=0;row<3;++row) {
                const double projection=field.projection[i][rows[row]];
                view[row][col]+=projection*coefficient;
                magnitude[row][col]+=std::abs(projection)*bound;
            }
        }
        for (unsigned row=0;row<3;++row) for (unsigned col=0;col<4;++col)
            for (unsigned i=0;i<4;++i) {
                chart_[row][col]+=view[row][i]*field.model[col][i];
                magnitude_[row][col]+=magnitude[row][i]*std::abs(double(field.model[col][i]));
            }
    }
    // Raster writes from an undeformed rigid mesh fit its immutable local
    // envelope under the sampled pose. A pole, wrap or uncertain primitive
    // rejection (which can emit a sentinel vertex) still owns the scissor.
    Rect rigid_bounds(Rect full,const Viewport &vp,const Bounds &bounds) const {
        if (check_winding_)return full;
        const auto box=project<true>(bounds[0],bounds[1]);
        if (!box || (check_clip_ && inside(*box)!=1))return full;
        return raster_box(full,vp,*box);
    }

    // Use one projector per mesh. Sequential strips and fans share the
    // bounded coordinates and the clip classification of two vertices.
    template<bool bounds_only=false>
    Primitive primitive(Rect full,const Viewport &vp,mesh::Topology topology,unsigned triangle,
                        const auto &position) {
        Primitive result{{full,{},false},mesh::triangle_indices(topology,triangle)};
        if (triangle && triangle==next_triangle_ && topology!=mesh::Topology::triangles) {
            mesh::advance_triangle(topology,corners_[0],corners_[1],corners_[2]);
        } else {
            corners_[0]=sample(position(result.indices[0]));
            corners_[1]=sample(position(result.indices[1]));
        }
        corners_[2]=sample(position(result.indices[2]));
        next_triangle_=triangle+1;
        const auto &a=corners_[0].point,&b=corners_[1].point,&c=corners_[2].point;
        if (!a || !b || !c) return result;
        if (check_clip_) {
            const int clip=std::min({corners_[0].clip,corners_[1].clip,corners_[2].clip});
            if (clip<0) return {};
            if (!clip) return result;
        }
        if (check_winding_) {
            const auto left=product(difference((*b)[0],(*a)[0]),difference((*c)[1],(*a)[1]));
            const auto right=product(difference((*b)[1],(*a)[1]),difference((*c)[0],(*a)[0]));
            const auto area=difference(left,right);
            const bool reversed=mesh::reverse_winding(topology,triangle);
            if (reversed ? area.low()>0 : area.high()<0) return {};
            if (area.low()<=0 && area.high()>=0) return result;
        }
        result.footprint.bounds=raster_box(full,vp,*a,*b,*c);
        if constexpr (bounds_only)return result;

        // Include GS truncation, the aperture/viewport f32 operations and
        // reserve a quarter pixel for raster rounding. Only unclipped
        // vertices may participate in a shared-edge proof.
        const auto center=vp.logical[0]*0.5f;
        const std::array<double,2> extent{vp.physical[0],vp.physical[1]};
        const std::array density{extent[0]/vp.logical[0],extent[1]/vp.logical[1]};
        result.footprint.inside=true;
        // Every source corner has a bounded, positive-W projection and passed
        // the program's clip/winding tests. The raster VS emits screen XY with
        // W=1, so clipping to the viewport can only remove part of this hull.
        // A shared-edge proof still requires all original vertices inside.
        result.footprint.hull=true;
        for (unsigned i=0;i<3;++i) {
            const auto &corner=*corners_[i].point;
            std::array<double,2> pixel{};
            for (unsigned axis=0;axis<2;++axis) {
                const auto bias=double(vp.offset16[axis])/16;
                const auto aperture=axis ? 1.0 : double(vp.x_scale);
                const auto origin=axis ? 0.0 : double(center);
                const auto v=(corner[axis].center-bias-origin)*aperture+origin;
                pixel[axis]=v*density[axis];
                const auto error=(corner[axis].error+1.0/16)*aperture*density[axis]+
                    (std::abs(corner[axis].center)+std::abs(bias)+2*origin+
                     double(vp.logical[axis]))*aperture*density[axis]*0x1p-20;
                const auto margin=error+0.25;
                result.footprint.error=std::max(result.footprint.error,margin);
                result.footprint.inside &= pixel[axis]>margin && pixel[axis]<extent[axis]-margin;
            }
            result.footprint.xy[i]={pixel[0],pixel[1]};
        }
        return result;
    }

    static bool disjoint(const Primitive &a,const Primitive &b,const auto &position) {
        using namespace scene_snapshot_batch;
        if (!snapshot_conflict(a.footprint.bounds,color,b.footprint.bounds,color)) return true;
        if (!a.footprint.inside || !b.footprint.inside) return false;
        // Equal CPU projections alone do not prove an invariant GPU edge:
        // distinct source points could round to the same chart position.
        // The ordinary model shader's position depends only on local XYZ
        // and the shared uniforms, and its clip-space output is invariant.
        for (unsigned i=0;i<3;++i) for (unsigned j=0;j<3;++j) {
            if (a.footprint.xy[i]!=b.footprint.xy[j] || a.indices[i]==b.indices[j]) continue;
            const auto &p=position(a.indices[i]);
            const auto &q=position(b.indices[j]);
            for (unsigned axis=0;axis<3;++axis)
                if (std::bit_cast<std::uint32_t>(p[axis])!=std::bit_cast<std::uint32_t>(q[axis])) return false;
        }
        return scene_snapshot_batch::disjoint(a.footprint,b.footprint);
    }

    Rect triangle_bounds(Rect full,const Viewport &vp,mesh::Topology topology,unsigned count,
                         const auto &position) {
        Rect area{};
        for (unsigned i=0;i<count && area!=full;++i)
            area=scene_snapshot_batch::unite(area,primitive<true>(full,vp,topology,i,position).footprint.bounds);
        return area;
    }

    // Only independent triangles may run a whole coverage pass together.
    // Keep short spans paired and contiguous to avoid extra draw calls.
    bool coverage_runs(Rect full,const Viewport &vp,mesh::Topology topology,unsigned count,
                       const auto &position,const auto &record) {
        std::array<Primitive,8> batch;
        unsigned first=0,size=0,ordered=0;
        const auto flush=[&] {
            if (size<3)return true;
            if (ordered<first && !record(ordered,first,true))return false;
            ordered=first+size;
            return record(first,ordered,false);
        };
        for (unsigned at=0;at<count;++at) {
            const auto shape=primitive(full,vp,topology,at,position);
            if (size && (size==batch.size() || !std::ranges::all_of(std::span(batch).first(size),
                    [&](const auto &prior) { return disjoint(prior,shape,position); }))) {
                if (!flush())return false;
                size=0;
            }
            if (!size)first=at;
            batch[size++]=shape;
        }
        return flush() && (ordered==count || record(ordered,count,true));
    }
};

} // namespace ps2::renderer::gpu::hw::raster
