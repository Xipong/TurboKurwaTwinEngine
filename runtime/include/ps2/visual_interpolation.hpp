#pragma once
#include "ps2/camera_pose.hpp"
#include "ps2/visual_timeline.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace ps2::visual_state {
using scene_source::Basis;
using scene_source::Camera;
using scene_source::Matrix;
using scene_source::Vector;
inline constexpr std::int64_t tick_ns=scene_source::nominal_tick_ns;

// Match effect_camera.vert. A library lerp can fuse the multiply-add and
// change a rounded colour channel by one even for finite byte inputs.
// Attributes are independent lanes. In particular -0 to +0 can have a
// different sign from the first endpoint even when all lanes compare equal.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("fp-contract=off")
#endif
inline float mix_component(float a,float b,float t) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    if(t==0)return a;
    if(t==1)return b;
    if(!(t>0 && t<1) || !std::isfinite(a) || !std::isfinite(b))return std::lerp(a,b,t);
    if((a<=0 && b>=0) || (a>=0 && b<=0))return t*b+(1-t)*a;
    const auto value=a+t*(b-a);
    return b>a ? std::min(b,value) : std::max(b,value);
}
inline Vector mix_components(const Vector &a,const Vector &b,float t) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
#if defined(__SSE2__)
    const auto x=_mm_loadu_ps(a.data()),y=_mm_loadu_ps(b.data());
    const auto magnitude=_mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const auto infinity=_mm_castsi128_ps(_mm_set1_epi32(0x7f800000));
    const auto finite=[&](auto v){return _mm_cmplt_ps(_mm_and_ps(v,magnitude),infinity);};
    if(t>0 && t<1 && _mm_movemask_ps(_mm_and_ps(finite(x),finite(y)))==15) {
        // Weighted endpoints across zero prevent overflow in the difference.
        // On the same side, round the difference and clamp to the destination.
        const auto zero=_mm_setzero_ps(),weight=_mm_set1_ps(t);
        const auto same=_mm_or_ps(_mm_and_ps(_mm_cmpgt_ps(x,zero),_mm_cmpgt_ps(y,zero)),
                                  _mm_and_ps(_mm_cmplt_ps(x,zero),_mm_cmplt_ps(y,zero)));
        const auto delta=_mm_sub_ps(_mm_and_ps(same,y),_mm_and_ps(same,x));
        const auto linear=_mm_add_ps(x,_mm_mul_ps(weight,delta));
        const auto up=_mm_cmpgt_ps(y,x);
        const auto clamped=_mm_or_ps(_mm_and_ps(up,_mm_min_ps(linear,y)),
                                     _mm_andnot_ps(up,_mm_max_ps(linear,y)));
        const auto across=_mm_add_ps(_mm_mul_ps(weight,y),_mm_mul_ps(_mm_set1_ps(1-t),x));
        Vector result;
        _mm_storeu_ps(result.data(),_mm_or_ps(_mm_and_ps(same,clamped),_mm_andnot_ps(same,across)));
        return result;
    }
#endif
    Vector out;
    for(unsigned i=0;i<4;++i)out[i]=mix_component(a[i],b[i],t);
    return out;
}
#if defined(__SSE2__)
namespace tint_detail {
// Byte endpoints and 0<t<1 certify that every result is in [0,255].
// Retain the scalar rounding points, including (1-t)*a for a fade to zero.
inline std::uint32_t mix_interior_tint(std::uint32_t from,std::uint32_t to,float t) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    const auto unpack=[](std::uint32_t rgba) {
        const auto zero=_mm_setzero_si128();
        const auto bytes=_mm_cvtsi32_si128(std::bit_cast<std::int32_t>(rgba));
        return _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(bytes,zero),zero));
    };
    const auto a=unpack(from),b=unpack(to);
    const auto linear=_mm_add_ps(a,_mm_mul_ps(_mm_set1_ps(t),_mm_sub_ps(b,a)));
    const auto fade=_mm_mul_ps(_mm_set1_ps(1-t),a);
    const auto zero=_mm_cmpeq_ps(b,_mm_setzero_ps());
    const auto value=_mm_or_ps(_mm_and_ps(zero,fade),_mm_andnot_ps(zero,linear));

    // The integer and its half-step are exactly representable. Compare to
    // that threshold: adding .5 to value can double-round just below a tie.
    const auto integer=_mm_cvttps_epi32(value);
    const auto half=_mm_add_ps(_mm_cvtepi32_ps(integer),_mm_set1_ps(.5f));
    const auto rounded=_mm_sub_epi32(integer,_mm_castps_si128(_mm_cmpge_ps(value,half)));
    const auto words=_mm_packs_epi32(rounded,rounded);
    return static_cast<std::uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words,words)));
}
} // namespace tint_detail
#endif
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif
inline Vector mix(const Vector &a,const Vector &b,float t) noexcept {
    if(t==0 || a==b)return a;
    if(t==1)return b;
    return mix_components(a,b,t);
}
namespace tint_detail {
#if defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
// Keep the unrestricted std::lerp/lround path out of held and interior samples.
[[gnu::cold]]
#endif
inline std::uint32_t general_tint(std::uint32_t from,std::uint32_t to,float t) noexcept {
    const auto rgba=[](std::uint32_t color) {
        return Vector{float(color&255),float(color>>8&255),float(color>>16&255),float(color>>24)};
    };
    const auto channels=mix_components(rgba(from),rgba(to),t);
    std::uint32_t tint{};
    for(unsigned i=0;i<4;++i)
        tint|=std::uint32_t(std::clamp(std::lround(channels[i]),0l,255l))<<(8*i);
    return tint;
}
} // namespace tint_detail
inline std::uint32_t mix_tint(std::uint32_t from,std::uint32_t to,float t) noexcept {
    if(from==to || t==0)return from;
    if(t==1)return to;
    // At the exact midpoint each byte is ceil((a+b)/2). Use the equivalent
    // OR-floor(XOR/2): mask off cross-byte shifts, then no lane can borrow.
    if(t==.5f)return (from|to)-(((from^to)>>1)&0x7f7f7f7fu);
#if defined(__SSE2__)
    if(t>0 && t<1)return tint_detail::mix_interior_tint(from,to,t);
#endif
    return tint_detail::general_tint(from,to,t);
}
// A sealed interval owns the sign choice and angular distance. Keep the
// original double arithmetic for the two phase-dependent sine weights.
struct RotationArc {
    Vector from{},to{};
    double angle{},inverse{};
    RotationArc()=default;
    RotationArc(const Vector &a,const Vector &b) noexcept :from(a),to(b) {
        auto cosine=scene_camera::detail::dot(from,to,4);
        if(cosine<0) {cosine=-cosine;for(auto &v:to)v=-v;}
        if(cosine>0.9995)return;
        angle=std::acos(std::clamp(cosine,-1.,1.));
        inverse=1./std::sin(angle);
    }
    Vector at(float t) const noexcept {
        if(!inverse)return scene_camera::detail::normalize(mix(from,to,t));
        const auto left=std::sin((1.-t)*angle)*inverse,right=std::sin(t*angle)*inverse;
        Vector out;
        for(unsigned i=0;i<4;++i)out[i]=float(from[i]*left+to[i]*right);
        return out;
    }
};

inline Matrix basis_matrix(const Basis &basis) noexcept {
    return {basis[0],basis[1],basis[2],{0,0,0,1}};
}

// Exact samples and cuts do not prepare coefficients. Validate a translated
// basis once, even when it stays fixed: singular or sheared axes are a cut.
struct TransformMotion {
    enum class Kind { unprepared,preparing,cut,translation,rotation };
    struct Coefficients {
        RotationArc arc;
        Vector from_scale{},to_scale{};
        // A held basis needs only a yes/no certificate, not the normalized
        // rotation and scale. Compare the three off-diagonal entries of its
        // column Gram to the product of their squared norms. The ratios are
        // squared cosines; using binary64 keeps every binary32 product in
        // range. Resolve the guard band around the rounded 0.001 cutoff exactly.
        static bool translation_basis(const Basis &a) noexcept {
            double length2[3];
            for(unsigned i=0;i<3;++i) {
                length2[i]=scene_camera::detail::dot(a[i],a[i]);
                if(a[i][3]!=0 || !(length2[i]>0) || !std::isfinite(length2[i]))return false;
            }
            constexpr double lo=.001-0x1p-20, hi=.001+0x1p-20;

            for(unsigned i=1;i<3;++i)for(unsigned j=0;j<i;++j) {
                const double cross=scene_camera::detail::dot(a[i],a[j]);
                const double square=cross*cross, norm=length2[i]*length2[j];
                if(square>hi*hi*norm)return false;
                if(square>=lo*lo*norm) {
                    // Reproduce the original rounded columns for this pair
                    // only. A reflection negates column zero; if that changes
                    // the decision (e.g. directed rounding), resolve it with
                    // the original handedness calculation.
                    Vector x{},y{};
                    const double lx=std::sqrt(length2[i]),ly=std::sqrt(length2[j]);
                    for(unsigned k=0;k<3;++k) {x[k]=float(a[i][k]/lx);y[k]=float(a[j][k]/ly);}
                    const bool fits=std::abs(scene_camera::detail::dot(x,y))<=.001;
                    if(j==0) {
                        for(auto &v:y)v=-v;
                        if(fits!=(std::abs(scene_camera::detail::dot(x,y))<=.001))
                            return scene_camera::detail::scaled_basis(a).has_value();
                    }
                    if(!fits)return false;
                }
            }
            // Normalizing an f32 column in double and rounding its entries
            // to f32 perturbs each unit vector by < 2^-22 in 2-norm, so
            // its pairwise dots move by less than the 2^-20 guard band.
            // In the certified band det(Gram) is within 1e-5 of 1, so either
            // handedness passes after the existing reflection correction.
            return true;
        }
        Kind prepare(const Matrix &a,const Matrix &b) noexcept {
            if(!scene_camera::detail::finite(a[3]) || !scene_camera::detail::finite(b[3]) ||
               a[3][3]!=1.f || b[3][3]!=1.f)return Kind::cut;
            if(a[0]==b[0] && a[1]==b[1] && a[2]==b[2])
                return translation_basis({a[0],a[1],a[2]}) ? Kind::translation : Kind::cut;
            const auto from=scene_camera::detail::scaled_basis({a[0],a[1],a[2]});
            if(!from)return Kind::cut;
            const auto to=scene_camera::detail::scaled_basis({b[0],b[1],b[2]});
            if(!to || std::signbit(from->scale[0])!=std::signbit(to->scale[0]))return Kind::cut;
            from_scale=from->scale;
            to_scale=to->scale;
            arc=RotationArc(scene_camera::detail::quaternion(from->rotation),
                            scene_camera::detail::quaternion(to->rotation));
            return Kind::rotation;
        }
    };
    mutable std::atomic<Kind> kind{};
    mutable Coefficients shared;

    TransformMotion()=default;
    // A publisher grouping many draws can classify one pair up front.
    // Other publishers retain lazy preparation at the first interior sample.
    TransformMotion(const Matrix &a,const Matrix &b) noexcept {
        kind.store(shared.prepare(a,b),std::memory_order_relaxed);
    }
    bool rotating() const noexcept {return kind.load(std::memory_order_acquire)==Kind::rotation;}

    Matrix at(const Matrix &a,const Matrix &b,float t) const noexcept {
        if(t==0)return a;
        if(t==1)return b;
        const auto interpolate=[&](Kind motion,const Coefficients &value) {
            if(motion==Kind::cut)return a;
            const auto position=mix(a[3],b[3],t);
            if(motion==Kind::translation)return Matrix{a[0],a[1],a[2],position};
            auto axes=scene_camera::detail::basis(value.arc.at(t));
            const auto scale=mix(value.from_scale,value.to_scale,t);
            for(unsigned column=0;column<3;++column)
                for(unsigned row=0;row<3;++row)axes[column][row]*=scale[column];
            return Matrix{axes[0],axes[1],axes[2],position};
        };
        auto state=kind.load(std::memory_order_acquire);
        if(state==Kind::unprepared &&
           kind.compare_exchange_strong(state,Kind::preparing,std::memory_order_acquire)) {
            state=shared.prepare(a,b);
            kind.store(state,std::memory_order_release);
        }
        // A concurrent first reader can sample its immutable keys directly.
        // Never block a recording or read another owner's unfinished fields.
        if(state==Kind::preparing) {
            Coefficients local;
            return interpolate(local.prepare(a,b),local);
        }
        return interpolate(state,shared);
    }
    Basis at(const Basis &a,const Basis &b,float t) const noexcept {
        const auto value=at(basis_matrix(a),basis_matrix(b),t);
        return {value[0],value[1],value[2]};
    }
};

// Adapters may observe samples without attaching any guest state to a curve.
struct NoCameraTrace {
    static void sample(const auto &,std::int64_t) noexcept {}
};
template<class Observer=NoCameraTrace> class CameraInterval {
    Camera from_,to_;
    std::shared_ptr<const CameraInterval> sealed_arrival_;
    bool requested_{};
    enum class Motion { cut, stationary, fixed_axes, moving };
    struct Coefficients {
        Motion motion{Motion::cut};
        RotationArc arc;
    };
    mutable std::once_flag prepared_;
    mutable Coefficients coefficients_;
    const Coefficients &coefficients() const noexcept {
        std::call_once(prepared_,[this] {
            if(!scene_camera::compatible(from_,to_))return;
            if(from_.axes==to_.axes) {
                const bool held=from_.view==to_.view && from_.projection==to_.projection &&
                                from_.eye==to_.eye && from_.bias_zoom==to_.bias_zoom;
                coefficients_.motion=held ? Motion::stationary : Motion::fixed_axes;
                return;
            }
            coefficients_={Motion::moving,{scene_camera::detail::quaternion(from_.axes),
                                           scene_camera::detail::quaternion(to_.axes)}};
        });
        return coefficients_;
    }
public:
    VisualTime begin,end;
    CameraInterval(const Camera &from,const Camera &to,bool cut,
                  std::shared_ptr<const CameraInterval> sealed_arrival={}) noexcept
        :from_(from),to_(to),sealed_arrival_(std::move(sealed_arrival)),
         requested_(!cut && ordered(from.time,to.time)),begin(from.time),end(to.time) {}
    // Diagnostic observation on either thread never joins a render-owned computation.
    bool continuous() const noexcept {return requested_ && scene_camera::compatible(from_,to_);}
    std::uint64_t begin_sample() const noexcept {return from_.sample;}
    Camera sample(std::int64_t time_ns) const noexcept {
        Observer::sample(*this,time_ns);
        if(time_ns>=end.time_ns)return to_;
        if(sealed_arrival_)return sealed_arrival_->sample(time_ns);
        if(!requested_)return ordered(begin,end) ? from_ : to_;
        if(time_ns<=begin.time_ns)return from_;
        // Exact source samples and cuts need no interpolation coefficients.
        const auto &segment=coefficients();
        if(segment.motion==Motion::cut)return from_;
        if(segment.motion==Motion::stationary)return to_;
        const auto t=phase(from_.time,to_.time,time_ns);
        auto sampled=to_;
        sampled.time.time_ns=time_ns;
        sampled.eye=mix(from_.eye,to_.eye,t);
        sampled.bias_zoom=mix(from_.bias_zoom,to_.bias_zoom,t);
        if(segment.motion==Motion::fixed_axes) {
            // With fixed axes, -R^T*eye + bias is affine. Interpolate the
            // authored translation directly, preserving held VU rounding.
            sampled.view[3]=mix(from_.view[3],to_.view[3],t);
        } else {
            sampled.axes=scene_camera::detail::basis(segment.arc.at(t));
            sampled.view=scene_camera::view_from_pose(sampled.axes,sampled.eye,sampled.bias_zoom);
        }
        for(unsigned i=0;i<3;++i)
            sampled.projection[i][i]=std::lerp(from_.projection[i][i],to_.projection[i][i],t);
        return sampled;
    }
    std::uint64_t epoch() const noexcept {return to_.time.epoch;}
    const Camera &endpoint() const noexcept {return to_;}
};

struct ParticleTurn {
    // A single atomic contains the entire result. Concurrent readers can
    // derive it independently from these same immutable endpoints.
    static constexpr float no_heading=4.f; // atan2 lies in [-pi, pi]
    struct Heading {float start,turn;};
    mutable std::atomic<Heading> heading{{no_heading,0.f}};
    static_assert(std::atomic<Heading>::is_always_lock_free);
    // Extents are linear. Interpolate the angle along its shortest arc so
    // a rotation cannot shrink the particle. Do not mix then replace xyzw.
    Vector sample(const Vector &a,const Vector &b,float t) const noexcept {
        if(t==0 || t==1 || (a[2]==b[2] && a[3]==b[3]))return mix(a,b,t);
        auto arc=heading.load(std::memory_order_relaxed);
        if(arc.start==no_heading) {
            arc.start=std::atan2(a[3],a[2]);
            arc.turn=std::remainder(std::atan2(b[3],b[2])-arc.start,2*std::acos(-1.f));
            heading.store(arc,std::memory_order_relaxed);
        }
        const auto angle=arc.start+t*arc.turn;
        return {std::lerp(a[0],b[0],t),std::lerp(a[1],b[1],t),std::cos(angle),std::sin(angle)};
    }
};

// Procedural rotations depend only on the two local Euler keys, their
// multiplication order and the interpolation phase. A reader can revisit
// an interval, or see a same-time edit, without keeping any source alive.
template<class Orientation> class ProceduralRotations {
    static constexpr unsigned capacity=128;
    static_assert(std::has_single_bit(capacity) && capacity>1);
    struct Key {
        Vector from{},to{};
        unsigned order{};
        bool matches(const Vector &a,const Vector &b,unsigned axes) const noexcept {
            return order==axes && !std::memcmp(&from,&a,sizeof a) && !std::memcmp(&to,&b,sizeof b);
        }
    };
    struct Entry {
        Key key;
        unsigned slot{capacity};
        visual_state::RotationArc arc;
    };
    std::vector<Entry> rows;
    // The local basis is a pure function of the two Euler keys, their order
    // and phase. Synchronous instances can reuse this numerical result even
    // when their parents, pivots, placements and readers are independent.
    // Keep only one such result per slot on this thread, never a scene lease.
    static const Matrix &evaluate(const Entry &row,float phase) {
        struct Result {
            Key key;
            float phase{-1.f};
            Matrix basis{};
        };
        static thread_local std::array<Result,capacity> results{};
        auto &out=results[row.slot];
        if(out.phase!=phase || !out.key.matches(row.key.from,row.key.to,row.key.order)) {
            out.basis=visual_state::basis_matrix(scene_camera::detail::basis(row.arc.at(phase)));
            out.phase=phase;
            out.key=row.key;
        }
        return out.basis;
    }
public:
    bool empty() const noexcept {return rows.empty();}
    const Matrix *find(unsigned joint,const Vector &from,const Vector &to,unsigned order,float phase) {
        const auto index=joint%capacity;
        if(index>=rows.size())return nullptr;
        auto &row=rows[index];
        if(row.slot==capacity || !row.key.matches(from,to,order))return nullptr;
        return &evaluate(row,phase);
    }
    void prepare(std::optional<Matrix> &result,unsigned joint,std::size_t count,
                 const Vector &from,const Vector &to,unsigned order,float phase) {
        const auto a=Orientation{}(from,order);
        const auto b=Orientation{}(to,order);
        if(!a || !b)return;
        const auto index=joint%capacity;
        if(joint>=count)return;
        if(index>=rows.size())rows.resize(std::min<std::size_t>(capacity,count));
        auto &row=rows[index];
        row.key={from,to,order};
        row.arc=visual_state::RotationArc(*a,*b);
        // The same local motion may occur on more than one joint. Compute
        // the slot once per pair. Collisions only replace the stored result,
        // since evaluate compares both complete keys and the axis order.
        std::uint32_t hash=order;
        for(unsigned axis=0;axis<3;++axis) {
            hash=hash*31u+std::bit_cast<std::uint32_t>(from[axis]);
            hash=hash*31u+std::bit_cast<std::uint32_t>(to[axis]);
        }
        row.slot=(hash*2654435769u)>>(32-std::countr_zero(capacity));
        result=evaluate(row,phase);
    }
};

// Publisher-owned double buffer. The adapter supplies the shape of the
// key and chooses channels. Only the immutable curve escapes to readers.
template<class Key,class Curve> class KeyHistory {
    std::array<std::optional<Key>,2> keys_;
    unsigned latest_{};
    VisualTime time_{},previous_time_{};
    std::shared_ptr<const Curve> curve_;
    std::uint64_t serial_{};
    bool stationary_{},observed_{},cut_at_time_{};
public:
    template<class Prepare>
    const std::shared_ptr<const Curve> &publish(VisualTime time,bool cut,std::uint64_t serial,unsigned fields,
                                                Prepare prepare) {
        // A held or observed key can be newer than the last stored segment.
        // Rewind against publisher time, before the value-reuse shortcut.
        if(curve_ && (time.epoch!=time_.epoch || time.time_ns<time_.time_ns))reset();
        // Advancing time seals the latest source key. Repeated edits at that
        // time overwrite only the other slot, including after observe().
        const bool advance=time!=time_;
        const auto slot=advance || observed_ ? 1-latest_ : latest_;
        const auto &last=keys_[latest_];
        const auto &previous=keys_[1-slot];
        const auto begin=advance ? time_ : previous_time_;
        const bool discontinuity=cut || (!advance && cut_at_time_);
        const bool compatible=curve_ && fields==curve_->fields && time.epoch==time_.epoch && !cut;
        const bool held=(!advance && serial && serial==serial_) || stationary_;
        const auto publish_leaf=[&](typename Curve::Leaf leaf) {
            curve_=std::make_shared<const Curve>(std::move(leaf),curve_.get());
        };
        prepare(keys_[slot],last,previous,begin,discontinuity,compatible,held,stationary_,time_,publish_leaf);
        latest_=slot;
        previous_time_=begin;
        time_=time;
        serial_=serial;
        cut_at_time_=discontinuity;
        observed_=false;
        return curve_;
    }
    void reset() noexcept { *this={}; }
    // A native owner has observed the same coefficients at this source time.
    // Advancing the observation requires neither a new curve nor resources.
    void observe(VisualTime time) noexcept {
        if(!curve_ || !ordered(time_,time))return;
        previous_time_=time_;time_=time;stationary_=true;observed_=true;cut_at_time_=false;
    }
};
} // namespace ps2::visual_state
