#pragma once
#include "at1/vulkan_scene.hpp"
#include "ps2/clip_transform.hpp"
#include "ps2/primitive_topology.hpp"
#include <algorithm>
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
    using Vector = scene_source::Vector;
    static constexpr unsigned capacity = 64;
    using Float = scene_source::ClipTransform::Column;
    using Batch = scene_source::ClipTransform::Batch;
    using Mask = int __attribute__((vector_size(16)));
    Vector points_[capacity];
    unsigned count_;

    static Batch transpose(Float a, Float b, Float c, Float d) noexcept {
        const auto ab = __builtin_shufflevector(a,b,0,4,1,5), cd = __builtin_shufflevector(c,d,0,4,1,5);
        const auto ef = __builtin_shufflevector(a,b,2,6,3,7), gh = __builtin_shufflevector(c,d,2,6,3,7);
        return {__builtin_shufflevector(ab,cd,0,1,4,5), __builtin_shufflevector(ab,cd,2,3,6,7),
                __builtin_shufflevector(ef,gh,0,1,4,5), __builtin_shufflevector(ef,gh,2,3,6,7)};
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
        for (unsigned i=0; i<count_; i+=4) {
            // Duplicate the last point in unused lanes. No unaligned read
            // crosses a vertex and no padding lane owns a face bit.
            const auto last=count_-1;
            const auto local=transpose(load(i),load(std::min(i+1,last)),
                                       load(std::min(i+2,last)),load(std::min(i+3,last)));
            const auto h=transform.points(local.x,local.y,local.z);
            const auto &v=pose.viewport;
            const auto packed=transpose(h.x*v[0]+h.w*v[2], h.y*v[1]+h.w*v[3],
                (h.z*pose.depth[0]+h.w*pose.depth[1])/pose.depth[2], h.w);
            static_assert(sizeof(packed)==4*sizeof(Vector));
            std::memcpy(points_+i,&packed,sizeof(packed));
        }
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
            back |= bits(area<=0)<<i;
            front |= bits(area>=0)<<i;
            px=x; py=y; pw=w;
        }
        const auto reversed=facing>0 ? strips.odd : ~strips.odd;
        return strips.faces & ~(rejected | (reversed&front) | (~reversed&back));
    }
};

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

} // namespace ps2::renderer::gpu::hw
