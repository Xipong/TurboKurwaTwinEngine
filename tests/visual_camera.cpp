#include "ps2/visual_camera.hpp"
#include <cstdlib>

using namespace ps2::visual_state;
static void check(bool passed) {if(!passed)std::abort();}

static Camera camera(std::int64_t time,unsigned sample,float x) {
    constexpr Matrix identity{{{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,0,1}}};
    Camera value{1,2,sample,identity,identity,{identity[0],identity[1],identity[2]},
                 identity[3],{0,0,1,0},{1,time}};
    value.eye[0]=x;
    value.view[3][0]=-x;
    return value;
}

static void camera_projectors() {
    CameraProjectors cache;
    auto view=camera(10,1,2);
    auto model=view.projection;
    model[1][0]=.25f;
    using Bits=std::array<std::uint32_t,16>;
    for(unsigned pass=0;pass<3;++pass) {
        if(pass==1)view.view[3][0]=1.25f;
        if(pass==2)view.projection[0][0]=1.5f;
        cache.select(view);
        const auto combined=ps2::scene_camera::multiply(view.projection,view.view);
        for(unsigned i:{0u,1u,2u,3u,1u,4u,5u,0u}) {
            model[3][1]=float(i);
            const auto &value=cache.project(model);
            check(std::bit_cast<Bits>(value)==std::bit_cast<Bits>(ps2::scene_camera::multiply(combined,model)));
            check(&value==&cache.project(model));
        }
        const auto *held=&cache.project(model);
        auto alternate=model;
        alternate[0][1]=-0.f;
        check(&cache.project(alternate)!=held);
    }
    cache.reset();
    cache.select(view);
    check(cache.project(model)==ps2::scene_camera::multiply(
        ps2::scene_camera::multiply(view.projection,view.view),model));
}

int main() {
    camera_projectors();
    using Timeline=CameraTimeline<CameraTimelineObserver,20>;
    Timeline::Owner owner;
    check(!owner.seal(5).curve);
    owner.publish(camera(10,1,0));
    const auto first=owner.seal(15);
    owner.publish(camera(20,2,8),false,2);
    const auto original=owner.seal(20);
    const auto revision=owner.publish(camera(20,3,16));
    check(original.curve!=revision && revision->sample(15).eye[0]==4);
    check(original.curve->sample(20).eye[0]==8 && revision->sample(20).eye[0]==16);

    Timeline::Sampler sampler;
    Camera value;
    check(!sampler.sample(value,{},1,{},10));
    check(!sampler.sample(value,first.channel,2,first.curve,10));
    check(!sampler.sample(value,{},2,first.curve,10));
    auto empty=std::make_shared<const Timeline::Channel>();
    check(!sampler.sample(value,empty,1,{},10));
    check(sampler.sample(value,empty,1,first.curve,10) && value.eye[0]==0);
    const Timeline::Binding invalid[]{ {}, {empty,{}}, {{},revision} };
    sampler.begin(invalid,10);
    sampler.bind_recording(invalid,10);
    check(!sampler.sample(value,empty,1,{},10));
    for(auto mode:{SceneHistory::visual,SceneHistory::authored}) {
        sampler.begin(std::span(&first,1),15,mode);
        check(sampler.sample(value,first.channel,1,first.curve,15));
        check(value.eye[0]==(mode==SceneHistory::visual ? 4 : 0));
    }

    std::vector<Timeline::Binding> recording;
    for(const auto &key:{revision,original.curve,first.curve})
        Timeline::remember(recording,first.channel,1,key);
    Timeline::remember(recording,first.channel,2,revision);
    check(recording.size()==1 && recording.front().curve==revision);

    owner.publish(camera(30,4,36),true);
    check(owner.publish(camera(30,5,40))->sample(25).eye[0]==16);
    for(unsigned i=4;i<10;++i)owner.publish(camera(10*i,2+i,float(i)));
    check(!owner.current()->covers(15));
    sampler.begin({},15);
    sampler.bind_recording(recording,15);
    check(sampler.sample(value,first.channel,1,first.curve,15) && value.eye[0]==4);

    const auto delayed=owner.current();
    owner.publish(camera(5,20,64));
    check(owner.updates()!=first.channel && first.channel->lease()==delayed);
    const auto next=owner.updates();
    auto reset=camera(10,21,128);reset.time.epoch=2;
    owner.publish(reset);
    check(owner.updates()!=next && owner.current()->held());
}
