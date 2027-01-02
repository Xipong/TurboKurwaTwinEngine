#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace ps2::renderer::gpu {

// Borrow stable table nodes in publication order. Only visited occurrences
// survive into the next order. Finish before erasing absent owners; clear
// both hint lists before clearing the table.
template<class Table> class SceneRosterOrder {
    using Entry=typename Table::value_type;
    std::vector<Entry *> prior_,next_;
public:
    void begin() {next_.clear();}
    Entry *find(Table &table,const typename Table::key_type &key) const {
        if(next_.size()<prior_.size()) {
            auto *hint=prior_[next_.size()];
            if(hint->first==key)return hint;
        }
        const auto found=table.find(key);
        return found==table.end() ? nullptr : &*found;
    }
    void remember(Entry *entry) {next_.push_back(entry);}
    void finish() {prior_.swap(next_);next_.clear();}
    void clear() {prior_.clear();next_.clear();}
};

// Retired owners keep their old insertion ordinal in the new composition.
// Equal ordinals insert before earlier entries at the same position. Merge
// once so replacing a roster never shifts the live tape per owner.
template<class Action,class RetiredAction>
void insert_retired_actions(std::vector<Action> &actions,std::vector<RetiredAction> &retired) {
    if(retired.empty())return;
    if(retired.size()==1) {
        const auto &item=retired.front();
        actions.insert(actions.begin()+std::min(item.ordinal,actions.size()),item.copy());
        return;
    }
    std::ranges::stable_sort(retired,{},&RetiredAction::ordinal);
    std::vector<Action> merged;
    const auto total=actions.size()+retired.size();
    merged.reserve(total);
    auto live=actions.begin();
    std::vector<const RetiredAction *> pending;
    const auto emit_until=[&](std::size_t ordinal) {
        while(!pending.empty() && merged.size()<ordinal) {
            merged.push_back(pending.back()->copy());
            pending.pop_back();
        }
        const auto count=std::min(std::size_t(actions.end()-live),ordinal-merged.size());
        merged.insert(merged.end(),std::make_move_iterator(live),std::make_move_iterator(live+count));
        live+=count;
    };
    for(const auto &action:retired) {
        emit_until(action.ordinal);
        pending.push_back(&action);
    }
    emit_until(total);
    actions=std::move(merged);
}

// Discrete values activate at their timestamp. Keep the event spanning the
// cutoff and replace repeated publications at one timestamp without mutating
// the view of a previous reader. Callers reset this history on a chart cut.
template<class Event>
std::shared_ptr<const std::vector<Event>> publish_scene_event(
        const std::shared_ptr<const std::vector<Event>> &prior,Event next,std::int64_t cutoff,const auto &same) {
    std::size_t first=0;
    if(prior)while(first+1<prior->size() && (*prior)[first+1].activation_ns<=cutoff)++first;
    const bool changed=!prior || prior->empty() || !same(prior->back(),next);
    if(!changed && !first)return prior;
    auto events=std::make_shared<std::vector<Event>>();
    if(prior)events->assign(prior->begin()+first,prior->end());
    if(changed) {
        if(!events->empty() && events->back().activation_ns==next.activation_ns)events->back()=std::move(next);
        else events->push_back(std::move(next));
    }
    return events;
}

// The current resource lives on the draw. Only nonempty past intervals
// need leases. Unlike continuous coefficient samples, the boundary belongs
// to the new resource. An unchanged draw can still release expired history.
template<class T> struct SceneResourceWindow {
    struct Entry {
        std::shared_ptr<const T> value;
        std::int64_t until_ns{};
        std::int64_t since_ns{};
    };
    using Entries=std::vector<Entry>;
    using View=std::shared_ptr<const Entries>;
    static View advance(const View &past,const std::shared_ptr<const T> &previous,
                        std::int64_t since,std::int64_t now,std::int64_t cutoff,bool changed) {
        const bool append=changed && since<now;
        if(!append && (!past || past->empty()))return {};
        if(!append && past->front().until_ns>cutoff)return past;
        std::span<const Entry> kept;
        if(past)kept={std::ranges::upper_bound(*past,cutoff,{},&Entry::until_ns),past->end()};
        if(kept.empty() && !append)return {};
        auto history=std::make_shared<Entries>();
        history->reserve(kept.size()+append);
        history->assign(kept.begin(),kept.end());
        if(append)history->push_back({previous,now,since});
        return history;
    }
    // The first retained interval can start before the cutoff. Its start
    // cannot be recovered from the end of a discarded predecessor.
    struct Sample { const T *value; std::int64_t since_ns; };
    static Sample at(const Entries *past,std::int64_t time,const T *current,std::int64_t since) {
        if(!past || past->empty() || time>=past->back().until_ns)return {current,since};
        const auto &entry=*std::ranges::upper_bound(*past,time,{},&Entry::until_ns);
        return {entry.value.get(),entry.since_ns};
    }
};

} // namespace ps2::renderer::gpu
