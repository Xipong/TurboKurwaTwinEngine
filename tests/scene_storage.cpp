#include "scene_storage.hpp"
#include "scene_history.hpp"
#include "scene_prefix_cache.hpp"
#include "ps2/scene_retirement.hpp"
#include <cassert>
#include <cstdio>
#include <functional>

namespace gpu=ps2::renderer::gpu;
using namespace ps2::renderer;

static void geometry() {
    gpu::SceneGeometryHistory<int,3,2> history;
    auto a=std::make_shared<int>(1),b=std::make_shared<int>(2),c=std::make_shared<int>(3);
    history.remember(0,a);
    history.remember(2,b);
    history.remember(0,c);
    const auto one=[](int value){return value==1;};
    assert(history.find(0,one)==a && !history.find(2,one)); // same key and same bucket are not proof
    history.touch(a);
    assert(history.latest()==a);
    b.reset();
    assert(!history.find(2,one) && history.size()==2);
    history.remember(4,c); // overwrite the oldest live entry, not its lease
    assert(history.size()==2 && !history.find(0,one) && *a==1);
    int visits=0;
    history.visit_recent(a,2,[&](int value){++visits;return value==3;});
    assert(visits==2);
    a.reset();
    assert(!history.latest());
    history.clear();
    assert(!history.size() && c.use_count()==1);
}

static void indices() {
    gpu::WeakSceneIndex<int,int,unsigned,2> index;
    auto a=std::make_shared<int>(10),b=std::make_shared<int>(20);
    index.remember(1,a,12);
    auto [held,offset]=index.find(1);
    assert(held==a && offset==12);
    index.remember(2,b,24);
    b.reset();
    index.remember(3,a,36);
    assert(!index.find(2).first && index.find(1).second==12);
    index.remember(4,a,48);
    assert(index.size()==2 && *held==10);
    index.clear();
    assert(index.size()==0 && *held==10);
    gpu::SceneBindingRing<int,2> ring;
    assert(!ring.find([](int){return true;}));
    const auto match=[](int i){return i==1;};
    auto *first=ring.publish(1);
    ring.publish(2);
    assert(ring.find(match)==first);
    ring.publish(3);
    assert(!ring.find(match)); // a hit changes the fast path, not FIFO eviction
}

struct Publication {
    unsigned address{};
    std::function<void()> release;
    ~Publication() {if(release)release();}
};
using Pool=gpu::PublicationPool<Publication,2>;
using Batch=SceneRetirements<unsigned,8>;
using Lookup=SceneRetirementLookup<Batch>;
static void pooled() {
    auto pool=std::make_shared<Pool>();
    auto [a,warm]=pool->acquire(1);
    assert(!warm);
    auto reader=a;
    a.reset();
    auto [b,reused]=pool->acquire(1);
    assert(!reused);
    b->address=1;
    b.reset();
    auto [c,hit]=pool->acquire(2);
    assert(hit && c->address==1);
    c->address=2;
    reader.reset(); // return after resource selection changed
    auto release=[&](unsigned address) {
        pool->retire([=](auto value){return value==address;},[](const auto &v){return v.address;});
    };
    release(1);
    c.reset();
    auto [d,kept]=pool->acquire(2);
    assert(kept && d->address==2);
    auto [e,cold]=pool->acquire(2);
    assert(!cold);
    e->address=2;
    bool destroyed=false;
    e->release=[&] {destroyed=true;d.reset();}; // nested last return must not deadlock
    e.reset();
    release(2);
    assert(destroyed && !d);
    auto [fresh,stale]=pool->acquire(2);
    assert(!stale);
    fresh->address=8;
    pool.reset();
    assert(fresh->address==8);
}

static void retirement() {
    Batch batch{13,2,7};
    batch.append(14,3,4);
    batch.append(0,0,9);
    batch.append(17,1,1);
    batch.append(UINT32_MAX,10,3);
    Lookup lookup(batch);
    assert(!lookup.contains(0) && !lookup.contains(12) && lookup.contains(13) && lookup.contains(17));
    assert(!lookup.contains(18) && lookup.contains(UINT32_MAX));
    assert(lookup.ordered().ranges()[1].retired==4);
    std::vector<unsigned> stamps;
    batch.visit(14,17,[&](unsigned stamp){stamps.push_back(stamp);});
    assert((stamps==std::vector<unsigned>{7,4,1}));
    SceneRetirementPages pages;
    pages.mark(0);
    const Batch cross{(1u<<25)-1,2};
    assert(pages.may_touch(Lookup(cross)) && pages.may_touch(lookup));
    struct State {
        int visits{};
        static unsigned address(unsigned key) {return key;}
        void retire(const Lookup &) {++visits;}
    };
    ScenePublications<unsigned,State,std::hash<unsigned>> table;
    auto publish=[&](unsigned id,unsigned address) {
        table.publish_resource(table.admit(id,table.find(id)),address);
    };
    publish(20,15);publish(21,22);publish(14,23);publish(21,24);
    assert(table.find(14)->second.following==table.find(21));
    table.retire(lookup);
    assert(!table.last && table.entries.size()==1 && !table.find(21)->second.following);
    assert(table.find(21)->second.visits==1);
    table.admit(0x20000,nullptr);
    Batch zero{0,1};
    table.retire(Lookup(zero));
    assert(!table.find(0x20000));
}

struct Tile {unsigned width,height;};
static void ordered_storage() {
    std::vector<std::shared_ptr<int>> scenes;
    auto old=gpu::acquire_scene(scenes);
    auto other=gpu::acquire_scene(scenes);
    assert(old!=other);
    old.reset();
    assert(gpu::acquire_scene(scenes)==scenes.front());
    gpu::OrderedSceneStorage<Tile> storage;
    auto tile=[&](unsigned n) {
        return storage.acquire_best(n,n,[=] {return std::make_shared<Tile>(n,n);});
    };
    auto a=tile(9);
    std::weak_ptr<Tile> original=a;
    a.reset();
    auto b=tile(7); // no handoff yet
    assert(b!=original.lock());
    storage.handoff();
    // Locking the observer before acquisition would itself create a reader.
    {
        auto reused=tile(6);
        assert(reused==original.lock()); // b still has a reader
    }
    b.reset();
    storage.handoff();
    assert(tile(6)->width==7);
    assert(tile(10)->width==10 && original.expired());
    auto prepare=[](Tile &value){++value.width;};
    storage.clear();
    auto first=storage.acquire_exact(5,5,prepare);
    assert(first->width==1);
    storage.handoff();
    first.reset();
    assert(storage.acquire_exact(5,5,prepare)->width==2);
    storage.handoff();
    assert(storage.acquire_exact(5,6,prepare)->width==1);
}

struct Prefix : gpu::ScenePrefixRecord<int,int> {
    int key{};
    bool dead{};
    bool expired() const {return false;}
    bool retired() const {return dead;}
    bool matches(int id) const {return id==key;}
};
static void prefixes() {
    gpu::ScenePrefixCache<Prefix,int,2> cache;
    int target=1,other=2;
    assert(cache.can_capture_first(5,10) && !cache.can_capture_first(6,10));
    cache.pending=std::make_unique<Prefix>();
    cache.pending->recorder=&target;
    cache.pending->key=7;
    cache.pending->planes=std::make_shared<int>(8);
    cache.pending->pixels=5;
    cache.pending->speculative=true;
    cache.submit(7,other);
    assert(!cache.find(7));
    cache.submit(7,target);
    assert(*cache.find(7)->planes==8 && !cache.can_capture_first(3,10));
    cache.restored_by=&target;
    cache.submit(7,other);
    assert(!cache.can_capture_first(3,10));
    cache.submit(7,target);
    assert(cache.can_capture_first(3,10));
    assert(!cache.can_capture_first(1,4)); // budget shrink cannot wrap
    auto lease=cache.find(7)->planes;
    cache.reserve(9,10);
    assert(!cache.find(7) && *lease==8);
    auto owner=std::make_shared<std::array<int,2>>();
    gpu::SceneOperand operand(std::shared_ptr<int>(owner,&owner->front()));
    assert(!operand.matches(std::shared_ptr<int>(owner,&owner->back())));
    owner.reset();
    assert(operand.expired());
}

static void exchange() {
    gpu::ScenePrefixExchange<int,int> first,second;
    auto key=std::make_shared<const int>(3);
    auto plane=std::make_shared<const int>(7);
    auto pending=std::make_shared<std::atomic_bool>(false);
    assert(!gpu::capture_visible({}) && !gpu::capture_visible(pending));
    assert(gpu::capture_visible(pending,pending)); // same ordered recording only
    auto cancelled=first.publish(key,plane,pending);
    const auto match=[](const auto &value){return *value==3;};
    assert(!first.candidates(second,match).first);
    auto ready=std::make_shared<std::atomic_bool>(true);
    auto submitted=second.publish(key,plane,ready);
    assert(first.candidates(second,match).first==submitted);
    auto newer=first.publish(key,plane,ready);
    pending->store(true); // late completion cannot resurrect a replaced capture
    auto [primary,alternate]=first.candidates(second,match);
    assert(primary==newer && !alternate && primary!=cancelled);
    auto different=second.publish(std::make_shared<const int>(3),plane,ready);
    assert(first.candidates(second,match).second==different);
    second.reset();first.reset();
    assert(!first.candidates(second,match).first && *primary->planes==7);
}

static void scene_history() {
    struct Retired {std::size_t ordinal;int value;int copy() const {return value;}};
    std::vector<int> live{1,2,3};
    std::vector<Retired> retired{{1,4},{0,5},{1,6},{7,8}};
    gpu::insert_retired_actions(live,retired);
    assert((live==std::vector<int>{5,6,4,1,2,3,8}));
    struct Event {std::int64_t activation_ns;int value;};
    using Events=std::vector<Event>;
    const auto same=[](Event a,Event b){return a.value==b.value;};
    std::shared_ptr<const Events> events;
    events=gpu::publish_scene_event(events,Event{20,1},10,same);
    auto second=gpu::publish_scene_event(events,Event{25,2},15,same);
    auto revised=gpu::publish_scene_event(second,Event{25,3},15,same);
    assert(second->back().value==2 && revised->size()==2 && revised->back().value==3);
    assert(gpu::publish_scene_event(revised,Event{26,3},16,same)==revised);
    auto trimmed=gpu::publish_scene_event(revised,Event{35,3},25,same);
    assert(trimmed->size()==1 && trimmed->front().activation_ns==25);
    using History=gpu::SceneResourceWindow<int>;
    auto old=std::make_shared<const int>(20);
    auto empty=std::make_shared<const History::Entries>();
    assert(!History::at(empty.get(),10,nullptr,10).value);
    auto past=History::advance({},old,10,20,5,true);
    auto sample=History::at(past.get(),19,nullptr,20);
    assert(*sample.value==20 && sample.since_ns==10);
    sample=History::at(past.get(),20,nullptr,20);
    assert(!sample.value && sample.since_ns==20);
    const auto next=History::advance(past,old,20,30,20,true);
    sample=History::at(next.get(),24,old.get(),30);
    assert(sample.value==old.get() && sample.since_ns==20);
    assert(History::at(next.get(),30,old.get(),30).since_ns==30);
    assert(History::advance(past,old,20,20,5,true)==past);
    assert(!History::advance(past,old,20,35,20,false));
    assert(past->size()==1);
    using Table=std::map<int,int>;
    Table table{{1,42},{2,43}};
    gpu::SceneRosterOrder<Table> order;
    order.begin();order.remember(order.find(table,1));order.remember(order.find(table,2));order.finish();
    order.begin();
    assert(order.find(table,2)->second==43); // preceding order is only a hint
    order.remember(order.find(table,2));order.finish();
    table.erase(1);
    assert(!order.find(table,1));
    order.clear();
    gpu::IdleWorkspaces<int,2> idle;
    auto a=idle.acquire(),b=idle.acquire(),c=idle.acquire();
    *a=1;*b=2;*c=3;
    idle.release(std::move(a));idle.release(std::move(b));idle.release(std::move(c));
    idle.for_each([](int &v){v+=10;});
    assert(*idle.acquire()==11 && *idle.acquire()==12 && *idle.acquire()==0);
}

int main() {
    exchange();
    scene_history();
    geometry();indices();pooled();retirement();ordered_storage();prefixes();
    std::puts("PASS scene storage");
}
