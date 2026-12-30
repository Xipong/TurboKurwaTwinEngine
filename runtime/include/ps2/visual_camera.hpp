#pragma once
#include "ps2/published_lease.hpp"
#include "ps2/visual_interpolation.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace ps2::visual_state {

enum class SceneHistory { visual, authored };

// Camera projection and model products are pure functions of their matrix
// bits. Many native effects (and the vertices of a strip) share these values.
// A small bounded cache avoids multiplying the same matrices per primitive.
class CameraProjectors {
    using Bits=std::array<std::uint32_t,16>;
    static Bits bits(const Matrix &m) noexcept {return std::bit_cast<Bits>(m);}
    struct Model {Bits key;Matrix product;};
    std::optional<Bits> view_,projection_;
    Matrix camera_{};
    std::array<Model,4> models_{};
    unsigned count_{},next_{};
public:
    void reset() noexcept {view_.reset();projection_.reset();count_=next_=0;}
    void select(const Camera &camera) noexcept {
        const auto v=bits(camera.view),p=bits(camera.projection);
        if(view_==v && projection_==p)return;
        view_=v;projection_=p;
        camera_=scene_camera::multiply(camera.projection,camera.view);
        count_=next_=0;
    }
    const Matrix &project(const Matrix &model) noexcept {
        const auto key=bits(model);
        for(unsigned i=0;i<count_;++i)if(models_[i].key==key)return models_[i].product;
        const auto at=next_;
        models_[at]={key,scene_camera::multiply(camera_,model)};
        if(count_<models_.size())++count_;
        next_=(next_+1)%models_.size();
        return models_[at].product;
    }
};

struct CameraTimelineObserver : NoCameraTrace {
    static void published(const auto &,const Camera &,std::uint64_t) noexcept {}
    static void selected(const Camera &,std::int64_t,const auto &,bool,unsigned) noexcept {}
};

// One publication source owns a bounded history. A reader pins the selected
// interval for the entire observation, including all recording reuse probes.
template<class Observer=CameraTimelineObserver,std::int64_t HistoryNs=scene_source::visual_history_ns>
struct CameraTimeline {
    static_assert(HistoryNs>=0);
    using Segment=CameraInterval<Observer>;
    class Owner;
    class Curve : public CoefficientHistory<Segment> {
        // Only the owner may fill this once for a sealed source. The existing
        // curve allocation carries the closing leaf; no successor curve chain.
        mutable PublishedLease<Segment> forward_;
        friend class Owner;
    public:
        Curve(const Camera &from,const Camera &to,bool cut)
            :Curve(std::make_shared<const Segment>(from,to,cut),nullptr) {}
        using CoefficientHistory<Segment>::CoefficientHistory;
        Camera sample(std::int64_t time_ns) const noexcept {return this->segment_at(time_ns).sample(time_ns);}
        std::uint64_t epoch() const noexcept {return this->last_segment()->end.epoch;}
        std::int64_t end_time_ns() const noexcept {return this->last_segment()->end.time_ns;}
        const Camera &endpoint() const noexcept {return this->last_segment()->endpoint();}
        std::uint64_t end_sample() const noexcept {return endpoint().sample;}
        std::shared_ptr<const Segment> forward() const noexcept {return forward_.lease();}
    };
    using Channel=PublishedLease<Curve>;

    struct Binding {
        std::shared_ptr<const Channel> channel;
        std::shared_ptr<const Curve> curve;
    };

    class Owner {
        Camera last_{},previous_{};
        std::shared_ptr<const Curve> curve_;
        std::shared_ptr<const Segment> sealed_arrival_;
        std::shared_ptr<Channel> updates_;
        bool forward_pending_{},cut_at_time_{};
        // Same-timestamp edits can supersede an endpoint already sealed for a
        // consumer. Keep only weak references to those distinct sealed curves.
        std::vector<std::weak_ptr<const Curve>> pending_;
    public:
        bool resets_on(VisualTime time) const noexcept {
            return curve_ && (time.epoch!=curve_->epoch() || time.time_ns<last_.time.time_ns);
        }
        const std::shared_ptr<const Curve> &publish(Camera camera,bool cut=false,std::uint64_t source_token=0) {
            // A retained owner channel belongs to exactly one visual timeline.
            // Old surfaces and source markers must not see the new epoch.
            if(resets_on(camera.time))reset();
            if(curve_ && camera==last_ && !cut)return curve_;
            const bool advanced=camera.time!=last_.time;
            if(advanced) {
                previous_=last_;
                sealed_arrival_.reset();
            }
            // Coalescing an endpoint must not erase the discontinuity that
            // admitted it. Only a distinct source timestamp starts a new event.
            cut_at_time_=cut || (!advanced && cut_at_time_);
            auto leaf=std::make_shared<const Segment>(previous_,camera,cut_at_time_,sealed_arrival_);
            if(source_token)Observer::published(*leaf,camera,source_token);
            if(advanced) {
                for(const auto &weak:pending_)if(auto closing=weak.lock()) {
                    // Use the ordinary owner coefficient whenever possible. A
                    // same-time revision must not alter an older sealed endpoint.
                    if(closing->endpoint()==previous_)closing->forward_.publish(leaf);
                    else closing->forward_.publish(std::make_shared<const Segment>(closing->endpoint(),camera,cut_at_time_));
                    sealed_arrival_=leaf;
                }
                pending_.clear();
            }
            forward_pending_=false;
            curve_=std::make_shared<const Curve>(std::move(leaf),curve_.get(),HistoryNs);
            if(!updates_)updates_=std::make_shared<Channel>();
            updates_->publish(curve_);
            last_=std::move(camera);
            return curve_;
        }
        Binding seal(std::int64_t time_ns) {
            if(!curve_)return {};
            // A later same-time revision can change the endpoint, but an
            // admitted output may already have sampled its incoming interval.
            if(!sealed_arrival_)sealed_arrival_=curve_->last_segment();
            // A later key is only needed when the source seal lies beyond this
            // endpoint. Register once per curve; the next distinct key closes it.
            if(time_ns>curve_->end_time_ns() && !forward_pending_) {
                std::erase_if(pending_,[](const auto &weak){return weak.expired();});
                pending_.push_back(curve_);
                forward_pending_=true;
            }
            return {updates_,curve_};
        }
        void reset() noexcept {
            last_={};previous_={};curve_.reset();updates_.reset();sealed_arrival_.reset();
            forward_pending_=false;cut_at_time_=false;pending_.clear();
        }
        const std::shared_ptr<const Curve> &current() const noexcept {return curve_;}
        std::shared_ptr<const Channel> updates() const noexcept {return updates_;}
    };

    // Exact physical recordings can outlive the source marker. Accumulate their
    // owner histories during the existing World admission, not a render-time
    // prepass. The latest authored endpoint (including same-time revisions) is
    // independent of insertion order.
    static void remember(std::vector<Binding> &bindings,const std::shared_ptr<const Channel> &channel,
            std::uint64_t epoch,const std::shared_ptr<const Curve> &curve) {
        if(!channel || !curve || curve->epoch()!=epoch)return;
        const auto at=std::find_if(bindings.begin(),bindings.end(),[&](const Binding &binding) {
            return binding.channel==channel && binding.curve && binding.curve->epoch()==epoch;
        });
        if(at==bindings.end())bindings.push_back({channel,curve});
        else if(curve->end_time_ns()>at->curve->end_time_ns() ||
                (curve->end_time_ns()==at->curve->end_time_ns() &&
                 curve->end_sample()>at->curve->end_sample()))
            at->curve=curve;
    }

    // Every output and its reuse probes observe the owner histories published at
    // the admitted source seal, plus the first known closing segment. Pin these
    // before walking any draws. A source may be delayed without requiring either
    // the original draw's birth pose or a lucky preceding rendered output.
    class Sampler {
        struct Entry {
            std::shared_ptr<const Channel> channel;
            std::uint64_t epoch{};
            std::shared_ptr<const Curve> selected;
            std::shared_ptr<const Segment> forward;
            Camera value{};
            std::int64_t time{};
            bool sampled{};
            enum class Origin : unsigned { sealed, recording, live, draw } origin{};
        };
        std::vector<Entry> entries_;
        SceneHistory history_{SceneHistory::visual};
        auto find(const Channel *channel,std::uint64_t epoch,const Curve *captured=nullptr) {
            return std::find_if(entries_.begin(),entries_.end(),[&](const Entry &entry) {
                return entry.channel.get()==channel && entry.epoch==epoch && (channel || entry.selected.get()==captured);
            });
        }
        auto capture(const std::shared_ptr<const Channel> &channel,std::uint64_t epoch,
                     const std::shared_ptr<const Curve> &captured,std::int64_t time,typename Entry::Origin origin) {
            auto &entry=entries_.emplace_back();
            entry.channel=channel;
            entry.epoch=epoch;
            // A compacted live channel must not clamp an older sample to its
            // first future key while a draw or recording still owns the interval.
            if(channel && history_==SceneHistory::visual) {
                auto current=channel->lease();
                if(current && current->epoch()==epoch && current->covers(time)) {
                    entry.selected=std::move(current);
                    entry.origin=Entry::Origin::live;
                    return std::prev(entries_.end());
                }
            }
            if(!captured || captured->epoch()!=epoch) {
                entries_.pop_back();
                return entries_.end();
            }
            entry.selected=captured;
            entry.origin=origin;
            return std::prev(entries_.end());
        }
    public:
        void reset() noexcept {entries_.clear();}
        void begin(std::span<const Binding> source={},std::int64_t time=-1,
                   SceneHistory history=SceneHistory::visual) {
            reset();
            history_=history;
            entries_.reserve(source.size());
            for(const auto &binding:source) {
                if(!binding.channel || !binding.curve)continue;
                auto &entry=entries_.emplace_back();
                entry.channel=binding.channel;
                entry.epoch=binding.curve->epoch();
                entry.selected=binding.curve;
                if(history_==SceneHistory::visual && (time<0 || time>entry.selected->end_time_ns()))
                    entry.forward=binding.curve->forward();
            }
        }
        void bind_recording(std::span<const Binding> recording,std::int64_t time) {
            for(const auto &binding:recording) {
                if(!binding.channel || !binding.curve)continue;
                const auto epoch=binding.curve->epoch();
                auto at=find(binding.channel.get(),epoch);
                if(at!=entries_.end()) {
                    // A sealed owner is authoritative. Only repair a genuinely
                    // missing interval before that owner has been sampled.
                    if(!at->sampled && (!at->selected || !at->selected->covers(time)) &&
                       binding.curve->covers(time)) {
                        at->selected=binding.curve;
                        at->origin=Entry::Origin::recording;
                        at->forward.reset();
                    }
                    continue;
                }
                capture(binding.channel,epoch,binding.curve,time,Entry::Origin::recording);
            }
        }
        bool sample(Camera &out,const std::shared_ptr<const Channel> &channel,std::uint64_t epoch,
                const std::shared_ptr<const Curve> &captured,std::int64_t time) {
            if(!channel && !captured)return false;
            auto at=find(channel.get(),epoch,captured.get());
            if(at==entries_.end())
                at=capture(channel,epoch,captured,time,Entry::Origin::draw);
            if(at==entries_.end())return false;
            auto &entry=*at;
            if(!entry.sampled || entry.time!=time) {
                const bool forward=entry.forward && time>entry.selected->end_time_ns() &&
                    entry.forward->end.epoch==entry.epoch && entry.forward->begin.time_ns<=time;
                entry.value=forward ? entry.forward->sample(time) : entry.selected->sample(time);
                Observer::selected(entry.value,time,*entry.selected,forward,static_cast<unsigned>(entry.origin));
                entry.time=time;entry.sampled=true;
            }
            out=entry.value;
            return true;
        }
    };
};

} // namespace ps2::visual_state
