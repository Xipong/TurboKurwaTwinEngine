#pragma once
#include "at1/vulkan_scene.hpp"
#include "ps2/clip_transform.hpp"
#include "ps2/primitive_topology.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cfenv>
#include <limits>
#include <bit>
#include <cstring>
#include <cstdint>
#include <span>
#include <stdexcept>
#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace ps2::renderer::gpu::hw {

// Keep the homogeneous coordinates used by the material vertex shader.
// The 64-point limit belongs to the single-word NativeModelStrips face mask.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("fp-contract=off")
#endif
class NativeModelProjection {
    static_assert(std::numeric_limits<float>::is_iec559 && std::numeric_limits<float>::digits==24 &&
                  std::numeric_limits<double>::is_iec559 && std::numeric_limits<double>::digits==53);
    using Vector = scene_source::Vector;
    static constexpr unsigned capacity = 64;
    using Float = scene_source::ClipTransform::Column;
    using Batch = scene_source::ClipTransform::Batch;
    using Mask = int __attribute__((vector_size(16)));
    Vector points_[capacity];
    unsigned count_;
    float magnitude_{};

    static Batch transpose(Float a, Float b, Float c, Float d) noexcept {
        const auto ab = __builtin_shufflevector(a,b,0,4,1,5), cd = __builtin_shufflevector(c,d,0,4,1,5);
        const auto ef = __builtin_shufflevector(a,b,2,6,3,7), gh = __builtin_shufflevector(c,d,2,6,3,7);
        return {__builtin_shufflevector(ab,cd,0,1,4,5), __builtin_shufflevector(ab,cd,2,3,6,7),
                __builtin_shufflevector(ef,gh,0,1,4,5), __builtin_shufflevector(ef,gh,2,3,6,7)};
    }
    static Float abs_lanes(Float x) noexcept {
        return std::bit_cast<Float>(std::bit_cast<Mask>(x) & 0x7fffffff);
    }

    static Float max_lanes(Float a,Float b) noexcept {
        // Nonnegative IEEE bits are ordered, with NaNs above infinity.
        const auto ai=std::bit_cast<Mask>(a),bi=std::bit_cast<Mask>(b);
        const auto select=ai>bi;
        return std::bit_cast<Float>((ai&select)|(bi&~select));
    }

    // A triple product of finite binary32 values is representable as a
    // binary64 product plus its exact FMA residual. The full f32 exponent
    // span fits in binary64, even for the residual. Accumulate the six
    // signed products with error-free TwoSum; the largest nonzero component
    // then gives the exact sign (including genuine zero). No division by W.
    // Like the projection above, this assumes IEEE round-to-nearest and
    // no reassociation. Nonfinite coordinates cannot certify a winding.
    [[gnu::noinline]] static int exact_winding(const Vector &a,const Vector &b,const Vector &c) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        for(const auto *v:{&a,&b,&c})
            for(unsigned axis:{0u,1u,3u})
                if(!std::isfinite((*v)[axis]))return 2;
        if(std::fegetround()!=FE_TONEAREST)return 2;
        // Decode the f32 subnormal explicitly: a host configured to flush
        // denormal inputs must not erase the stored homogeneous coordinate.
        const auto widen=[](float f) {
            const auto bits=std::bit_cast<unsigned>(f),mag=bits&0x7fffffffu;
            if(mag>=0x00800000u)return double(f);
            const double value=std::ldexp(double(mag),-149);
            return bits>>31 ? -value : value;
        };
        const double ax=widen(a[0]),ay=widen(a[1]),aw=widen(a[3]);
        const double bx=widen(b[0]),by=widen(b[1]),bw=widen(b[3]);
        const double cx=widen(c[0]),cy=widen(c[1]),cw=widen(c[3]);
        // The middle tier needs no exponent restriction: products of two
        // f32 inputs are exact in binary64, and six rounded triple products
        // plus their sum incur < 2^-49 times their absolute sum in error.
        const std::array<double,6> xy{ax*by,-ax*cy,ay*cx,-ay*bx,aw*bx,-aw*cx};
        const std::array<double,6> z{cw,bw,bw,cw,cy,by};
        double sum=0,absolute=0;
        std::array<double,6> high{};
        for(unsigned i=0;i<6;++i) {
            high[i]=xy[i]*z[i];
            sum+=high[i];
            absolute+=std::abs(high[i]);
        }
        if(absolute==0)return 0;
        if(std::abs(sum)>absolute*0x1p-49)return sum>0 ? 1 : -1;
        std::array<double,12> expansion{};
        unsigned n=0;
        const auto add=[&](double value) {
            unsigned next=0;
            for(unsigned i=0;i<n;++i) {
                const double term=expansion[i],sum=value+term;
                const double b_virtual=sum-value;
                const double error=(value-(sum-b_virtual))+(term-b_virtual);
                if(error!=0)expansion[next++]=error;
                value=sum;
            }
            if(value!=0)expansion[next++]=value;
            n=next;
        };
        for(unsigned i=0;i<6;++i) {
            add(std::fma(xy[i],z[i],-high[i]));
            add(high[i]);
        }
        return n ? (expansion[n-1]>0 ? 1 : -1) : 0;
    }

    static std::uint64_t bits(Mask x) noexcept {
#if defined(__SSE2__)
        return unsigned(_mm_movemask_ps(std::bit_cast<Float>(x)));
#else
        return (x[0]&1) | (x[1]&2) | (x[2]&4) | (x[3]&8);
#endif
    }

public:
    static Vector viewport(Vector h, const Vector &v) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        h[0] = h[0]*v[0] + h[3]*v[2];
        h[1] = h[1]*v[1] + h[3]*v[3];
        return h;
    }

    NativeModelProjection(std::span<const mesh::ModelVertex> vertices,
                          const at1::vulkan_scene::ModelTransform &pose, float x_divisor = 1.f) {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        if (vertices.size() > capacity) throw std::invalid_argument("Model strip exceeds face mask");
        count_ = unsigned(vertices.size());
        const scene_source::ClipTransform transform(pose.matrix);
        const auto load = [&](unsigned i) {
            Float f;
            std::memcpy(&f,&vertices[i],sizeof(f));
            return f;
        };
        Float maxima{};
        for (unsigned i=0; i<count_; i+=4) {
            // Duplicate the last point in unused lanes. No unaligned read
            // crosses a vertex and no padding lane owns a face bit.
            const auto last=count_-1;
            const auto local=transpose(load(i),load(std::min(i+1,last)),
                                       load(std::min(i+2,last)),load(std::min(i+3,last)));
            const auto h=transform.points(local.x,local.y,local.z);
            const auto &v=pose.viewport;
            const auto x=h.x*v[0]+h.w*v[2], y=h.y*v[1]+h.w*v[3];
            maxima=max_lanes(maxima,max_lanes(abs_lanes(x),max_lanes(abs_lanes(y),abs_lanes(h.w))));
            const auto packed=transpose(x,y,(h.z*pose.depth[0]+h.w*pose.depth[1])/pose.depth[2], h.w);
            static_assert(sizeof(packed)==4*sizeof(Vector));
            std::memcpy(points_+i,&packed,sizeof(packed));
        }
        const auto mag=std::bit_cast<Mask>(maxima);
        magnitude_=std::bit_cast<float>(std::max({mag[0],mag[1],mag[2],mag[3]}));
        adjust_x(pose.depth[3],x_divisor);
    }

    std::span<const Vector> points() const noexcept { return {points_,count_}; }

    // Layout can depend on the unadjusted projection. Change X only, in
    // the same order as the shader, without re-evaluating the matrix.
    void adjust_x(float shift, float divisor) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        if (shift==0 && divisor==1) return;
        for (unsigned i=0; i<count_; ++i) {
            auto &p = points_[i];
            if (shift!=0) p[0] += shift*p[3];
            if (divisor!=1) p[0] /= divisor;
            const auto abs_x=std::bit_cast<unsigned>(p[0])&0x7fffffffu;
            magnitude_=std::bit_cast<float>(std::max(std::bit_cast<unsigned>(magnitude_),abs_x));
        }
    }

    std::uint64_t visible_faces(mesh::StripFaces strips, int facing) const {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        if ((strips.faces & 3) || unsigned(std::bit_width(strips.faces)) > count_)
            throw std::invalid_argument("Triangle outside projected strip");
        std::uint64_t rejected=0, back=0, front=0;
        Mask last{};
        Float px{},py{},pw{};
        // For six determinant monomials, at most five f32 roundings along
        // each path give < 2^-17 M^3 error for M=max |x,y,w|. The floor
        // covers flushed subnormal inputs/intermediates at M <= 2^24.
        // Larger values use exact expansion without trusting the SIMD sign.
        const double m=magnitude_;
        const float error=m<=0x1p24 ? float(m*m*m*0x1p-17+0x1p-72) :
            std::numeric_limits<float>::infinity();
        for (unsigned i=0; i<count_; i+=4) {
            const auto [x,y,z,w]=transpose(std::bit_cast<Float>(points_[i]),std::bit_cast<Float>(points_[i+1]),
                                          std::bit_cast<Float>(points_[i+2]),std::bit_cast<Float>(points_[i+3]));
            // Behind the eye a point can be outside both opposing planes.
            // A face is outside only if all three points share a plane.
            const Mask flags=((x < -w)&1) | ((x>w)&2) | ((y < -w)&4) | ((y>w)&8) | ((z<0)&16) | ((z>w)&32);
            const auto common=flags & __builtin_shufflevector(last,flags,2,3,4,5)
                                    & __builtin_shufflevector(last,flags,3,4,5,6);
            rejected |= bits(common!=0)<<i;
            last=flags;
            if (!facing) continue;

            // Lane k ends triangle (k-2,k-1,k), including across batches.
            // The authored mask removes both seed lanes after each restart.
            const auto ax=__builtin_shufflevector(px,x,2,3,4,5), bx=__builtin_shufflevector(px,x,3,4,5,6);
            const auto ay=__builtin_shufflevector(py,y,2,3,4,5), by=__builtin_shufflevector(py,y,3,4,5,6);
            const auto aw=__builtin_shufflevector(pw,w,2,3,4,5), bw=__builtin_shufflevector(pw,w,3,4,5,6);
            const auto area=ax*(by*w-y*bw) + ay*(x*bw-bx*w) + aw*(bx*y-x*by);
            // Unproved signs go to exact binary64 expansion, never rejection.
            back|=bits(area < -error)<<i;
            front|=bits(area > error)<<i;
            px=x; py=y; pw=w;
        }
        if(facing) {
            auto uncertain=strips.faces & ~(rejected|back|front);
            while(uncertain) {
                const unsigned k=std::countr_zero(uncertain);
                uncertain&=uncertain-1;
                const int sign=exact_winding(points_[k-2],points_[k-1],points_[k]);
                if(sign==2)continue;
                if(sign<=0)back|=std::uint64_t{1}<<k;
                if(sign>=0)front|=std::uint64_t{1}<<k;
            }
        }
        const auto reversed=facing>0 ? strips.odd : ~strips.odd;
        return strips.faces & ~(rejected | (reversed&front) | (~reversed&back));
    }
};

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

} // namespace ps2::renderer::gpu::hw
