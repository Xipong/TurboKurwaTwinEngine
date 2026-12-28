#pragma once
#include "ps2/camera_pose.hpp"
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
using scene_source::VisualTime;
inline constexpr std::int64_t tick_ns=scene_source::nominal_tick_ns;

inline bool ordered(VisualTime a,VisualTime b) noexcept {
    return a.epoch && a.epoch==b.epoch && a.time_ns>=0 && b.time_ns>a.time_ns;
}
inline float phase(VisualTime a,VisualTime b,std::int64_t time_ns) noexcept {
    if(!ordered(a,b) || time_ns>=b.time_ns)return 1.f;
    if(time_ns<=a.time_ns)return 0.f;
    return float(double(time_ns-a.time_ns)/double(b.time_ns-a.time_ns));
}
inline Vector mix_components(const Vector &a,const Vector &b,float t) noexcept {
    Vector out;
    for(unsigned i=0;i<4;++i)out[i]=std::lerp(a[i],b[i],t);
    return out;
}
inline Vector mix(const Vector &a,const Vector &b,float t) noexcept {
#if defined(__SSE2__)
    // Same rounding as four std::lerps. A line crossing zero uses the
    // weighted endpoints (its difference could overflow). Other lanes
    // use a rounded difference and clamp to the destination.
    const auto x=_mm_loadu_ps(a.data()),y=_mm_loadu_ps(b.data());
    if(t==0 || _mm_movemask_ps(_mm_cmpeq_ps(x,y))==15)return a;
    if(t==1)return b;
    if(t>0 && t<1 && _mm_movemask_ps(_mm_cmpord_ps(x,y))==15) {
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
#else
    if(t==0 || a==b)return a;
    if(t==1)return b;
#endif
    return mix_components(a,b,t);
}
inline std::uint32_t mix_tint(std::uint32_t from,std::uint32_t to,float t) noexcept {
    if(from==to || t==0)return from;
    if(t==1)return to;
    std::uint32_t tint{};
    for(unsigned shift=0;shift<32;shift+=8) {
        const auto channel=std::lround(std::lerp(float((from>>shift)&255),float((to>>shift)&255),t));
        tint|=std::uint32_t(std::clamp(channel,0l,255l))<<shift;
    }
    return tint;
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
        Kind prepare(const Matrix &a,const Matrix &b) noexcept {
            if(!scene_camera::detail::finite(a[3]) || !scene_camera::detail::finite(b[3]) ||
               a[3][3]!=1.f || b[3][3]!=1.f)return Kind::cut;
            const auto from=scene_camera::detail::scaled_basis({a[0],a[1],a[2]});
            if(!from)return Kind::cut;
            if(a[0]==b[0] && a[1]==b[1] && a[2]==b[2])return Kind::translation;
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

template<class Segment>
bool covers_time(std::span<const std::shared_ptr<const Segment>> leaves,std::int64_t time_ns) noexcept {
    const auto &first=*leaves.front();
    // Future samples hold the most recently authored value. Earlier samples
    // need a retained segment; a compacted live channel cannot supply them.
    return time_ns>=(ordered(first.begin,first.end) ? first.begin.time_ns : first.end.time_ns);
}
// Leaves contain coefficients only. A published view references a bounded
// time window of leaves, never another published view or a completed scene.
// This also covers a source paced ahead of its natural host deadline.
template<class Segment> class CoefficientHistory {
public:
    using Leaf=std::shared_ptr<const Segment>;
    using View=std::span<const Leaf>;
    CoefficientHistory(Leaf leaf,const CoefficientHistory *previous,
                       std::int64_t history_ns=scene_source::visual_history_ns) {
        View prior=previous ? previous->view() : View{};
        const auto time=leaf->end;
        if(!prior.empty()) {
            const auto last=prior.back()->end;
            if(time.epoch!=last.epoch || time.time_ns<last.time_ns)prior={};
            else if(time.time_ns==last.time_ns)prior=prior.first(prior.size()-1);
        }
        // Preserve the interval crossing the oldest supported sample.
        const auto oldest=time.time_ns-history_ns;
        while(prior.size()>1 && prior[1]->end.time_ns<=oldest)prior=prior.subspan(1);
        if(!prior.empty())previous_end_=prior.back()->end.time_ns;
        size_=prior.size()+1;
        if(size_>inline_.size())overflow_=std::make_unique<Leaf[]>(size_);
        auto *out=overflow_ ? overflow_.get() : inline_.data();
        std::copy(prior.begin(),prior.end(),out);
        out[prior.size()]=std::move(leaf);
    }
    View view() const noexcept {return {overflow_ ? overflow_.get() : inline_.data(),size_};}
    const Leaf &last_segment() const noexcept {return view().back();}
    std::size_t segment_index(std::int64_t time_ns) const noexcept {
        // Most outputs fall inside the latest interval. Equality still
        // belongs to the preceding author, even across a field-mask change.
        if(size_==1 || time_ns>previous_end_)return size_-1;
        const auto leaves=view();
        const auto at=std::lower_bound(leaves.begin(),leaves.end(),time_ns,[](const auto &leaf,std::int64_t time) {
            return leaf->end.time_ns<time;
        });
        return at==leaves.end() ? leaves.size()-1 : std::size_t(at-leaves.begin());
    }
    const Segment &segment_at(std::int64_t time_ns) const noexcept {
        return *view()[segment_index(time_ns)];
    }
    bool held() const noexcept {
        return size_==1 && !ordered(last_segment()->begin,last_segment()->end);
    }
    bool covers(std::int64_t time_ns) const noexcept {return covers_time<Segment>(view(),time_ns);}
private:
    // Two ticks of history and the preceding endpoint fit inline at 60 Hz.
    std::array<Leaf,3> inline_{};
    std::unique_ptr<Leaf[]> overflow_;
    std::size_t size_{};
    std::int64_t previous_end_{};
};
inline float continuous_phase(VisualTime begin,VisualTime end,std::int64_t time_ns,bool continuous) noexcept {
    if(continuous)return phase(begin,end,time_ns);
    // A cut takes effect at its author event; before it the old exact value
    // remains visible. An epoch reset has no earlier state in this timeline.
    return ordered(begin,end) && time_ns<end.time_ns ? 0.f : 1.f;
}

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
