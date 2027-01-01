#include "ps2/presentation_exchange.hpp"
#include "ps2/presented_history.hpp"
#include "input/scene_publication.hpp"
#include "input/pointer_queue.hpp"
#include <cassert>
#include <limits>
#include <memory>
#include <thread>

namespace {
using namespace desktop_input;

void exchange() {
    struct Source { std::uint64_t frame; };
    struct Receipt { bool shown{}; GeometryReceipt image; };
    ps2::PresentationExchange<Source,Receipt,2> frames;
    ps2::PresentedHistory<std::uint64_t,2> history;
    auto picture=std::make_shared<PresentedGeometry>();
    const std::weak_ptr<const PresentedGeometry> lifetime=picture;
    assert(frames.submit(4) && frames.submit(5));
    assert(!frames.submit(6,2,true) && !frames.submit(8,2,true));
    std::thread render([&] {
        assert(!frames.acknowledge(7,0,{true,{}}));
        assert(frames.acknowledge(5,0,{false,{}}));
        assert(frames.acknowledge(4,0,{true,{}}));
        assert(frames.acknowledge(6,0,{true,std::move(picture)}));
        assert(!frames.acknowledge(6,0,{true,{}}));
    });
    render.join();
    frames.drain([&](auto ready) {
        assert(ready.size()==3 && ready[0].source->frame==4 && ready[1].source->frame==5);
        assert(!ready[2].source && ready[2].frame==6 && ready[2].receipt.image);
        for(const auto &event:ready)if(event.receipt.shown)history.remember(event.frame);
        frames.reset_timeline(2);
        assert(!lifetime.expired());
    });
    assert(lifetime.expired() && !frames.acknowledge(8,0,{true,{}}));
    assert(frames.submit(4) && !frames.acknowledge(4,0,{true,{}}));
    assert(frames.acknowledge(4,2,{true,{}}));
    assert(!history.find([](auto frame){return frame==5;}));
    history.remember(9);
    assert(!history.find([](auto frame){return frame==4;}));
    assert(history.find([](auto frame){return frame==6;}));
}

void geometry() {
    auto first=std::make_shared<PresentedGeometry>();
    first->identity={4,2,7,1,6};
    first->bounds[0]={10,20,90,100};
    first->count=1;
    first->actions_revision=9;
    assert(first->contains(10,20) && !first->contains(90,99) && !first->contains(89,100));
    auto second=std::make_shared<PresentedGeometry>(*first);
    second->image=2;
    ++second->identity.source;
    assert(same_visible_ui(first,second));
    ++second->identity.viewport;
    assert(!same_visible_ui(first,second));
    second->count=geometry_capacity+1;
    assert(!second->contains(10,20));
    VisualCamera camera{1,1,4};
    assert(camera);
    camera.matrix[3]=std::numeric_limits<float>::quiet_NaN();
    assert(!camera);
}

void scene() {
    ScenePublication scenes;
    scenes.publish(0,{9,{},{},3});
    scenes.publish(0,{8,{},{},0});
    assert(!scenes.refresh() && scenes.shown().source==9 && scenes.shown().history_ticks==3);
    scenes.forget();
    scenes.publish(0,{2,{},{},0});
    assert(scenes.refresh() && !scenes.awaiting_picture() && scenes.shown().source==2);
    assert(!scenes.refresh());
    scenes.publish(0,{7,{},{},0});
    scenes.reset(0);
    assert(!scenes.refresh() && !scenes.shown().source);
    scenes.reset(3);
    scenes.publish(0,{9,{},{},0});
    scenes.publish(3,{1,{},{},0});
    assert(!scenes.refresh() && scenes.shown().source==1);
    scenes.forget();
    assert(scenes.refresh() && scenes.awaiting_picture() && !scenes.shown().source);
}

void gestures() {
    PointerQueue<3> queue;
    const auto cancel=queue.command_epoch(PointerAction::cancel);
    const auto wheel=queue.command_epoch(PointerAction::increment);
    assert(queue.push({PointerAction::activate},false));
    queue.pop();
    assert(queue.push({PointerAction::cancel},false));
    assert(queue.push({PointerAction::increment},false));
    assert(queue.push({PointerAction::hover},false));
    assert(queue.push({PointerAction::activate},false));
    queue.retire(false,false,true,false);
    assert(queue.command_epoch(PointerAction::cancel)!=cancel);
    assert(queue.command_epoch(PointerAction::decrement)==wheel);
    assert(queue.front()->action==PointerAction::increment);
    queue.pop();
    assert(queue.front()->action==PointerAction::activate);
    queue.capture(4);
    const auto gesture=queue.gesture();
    assert(queue.push({PointerAction::position,1,2,10,20,1,gesture,4},false));
    queue.release();
    queue.retire(true,false);
    assert(queue.front()->gesture==gesture && queue.gesture()==gesture);
    queue.retire();
    assert(!queue.front() && queue.gesture()!=gesture);
}
} // namespace

int main() {
    exchange();
    geometry();
    scene();
    gestures();
}
