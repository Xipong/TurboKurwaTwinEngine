#include "ps2/visual_interpolation.hpp"
#include <cstdlib>
#include <limits>

using namespace ps2::visual_state;
static void check(bool passed) { if(!passed)std::abort(); }

static void rewind_held_key() {
    struct Key { VisualTime begin,end; unsigned value; };
    struct Curve : CoefficientHistory<Key> {
        unsigned fields{1};
        using CoefficientHistory<Key>::CoefficientHistory;
    };
    KeyHistory<unsigned,Curve> history;
    auto publish=[&](std::int64_t tick,unsigned value) {
        VisualTime time{1,tick};
        return history.publish(time,false,0,1,[&](auto &out,const auto &last,const auto &previous,
                VisualTime begin,bool,bool compatible,bool held,bool &stationary,VisualTime,const auto &commit) {
            if(!compatible || !held || *last!=value) {
                commit(std::make_shared<Key>(Key{begin,time,value}));
                stationary=previous && *previous==value;
            }
            out=value;
        });
    };
    publish(0,1);
    publish(10,2);
    const auto held=publish(20,2);
    check(publish(30,2)==held);
    history.observe({1,40});
    const auto rollback=publish(25,2);
    check(rollback!=held && rollback->held() && rollback->view().size()==1);
    check(rollback->last_segment()->end.time_ns==25 && held->last_segment()->end.time_ns==20);
    check(publish(5,2)->last_segment()->end.time_ns==5);
}

static void attribute_rounding() {
    // At this phase the rounded product gives 240.5. A fused operation
    // returns the preceding float, which rounds to the wrong tint byte.
    constexpr float phase=0x1.f72c1ap-1f;
    check(mix_component(212,241,phase)==240.5f);
    check(mix_tint(212,241,phase)==241);
    check(std::signbit(mix_components({-0.f,0,0,0},{0.f,0,0,0},0.f)[0]));
    check(!std::signbit(mix_components({-0.f,0,0,0},{0.f,0,0,0},1.f)[0]));
    const auto check_vector=[](const Vector &a,const Vector &b,float t) {
        const auto mixed=mix_components(a,b,t);
        for(unsigned i=0;i<4;++i) {
            const auto expected=mix_component(a[i],b[i],t);
            check(std::bit_cast<std::uint32_t>(mixed[i])==std::bit_cast<std::uint32_t>(expected));
        }
    };
    constexpr auto max=std::numeric_limits<float>::max();
    constexpr auto tiny=std::numeric_limits<float>::denorm_min();
    for(float t:{0.f,tiny,.25f,.5f,.75f,std::nextafter(1.f,0.f),1.f}) {
        check_vector({-max,max,tiny,1.f},{max,-max,2*tiny,tiny},t);
        check_vector({-0.f,0.f,-0.f,0.f},{0.f,-0.f,-0.f,0.f},t);
    }
    // Held positions preserve the authored endpoint, including its sign.
    check(std::signbit(mix({-0.f,0,1,1},{0.f,0,1,1},.5f)[0]));
    std::uint32_t random=0xf14a96b3u;
    const auto next=[&] {random^=random<<13;random^=random>>17;random^=random<<5;return random;};
    for(unsigned i=0;i<100000;++i) {
        const auto a=std::ldexp(float(int(next()%65536)-32768),int(next()%40)-20);
        const auto b=std::ldexp(float(int(next()%65536)-32768),int(next()%40)-20);
        const auto t=float(next())/float(UINT32_MAX);
        check_vector({a,-a,b,-b},{b,b,a,a},t);
        const auto ca=next(),cb=next();
        std::uint32_t expected=0;
        for(unsigned shift=0;shift<32;shift+=8) {
            const auto value=mix_component(float((ca>>shift)&255),float((cb>>shift)&255),t);
            expected|=std::uint32_t(std::lround(value))<<shift;
        }
        check(mix_tint(ca,cb,t)==expected);
    }
}

static void tint_thresholds() {
    // The representable neighbor below 0.5 must stay below the half-step.
    check(mix_tint(0,1,std::nextafter(.5f,0.f))==0);
    // Fading to zero uses (1-t)*a. Evaluating a+t*(0-a) gives .5, not 0.
    check(mix_tint(3,0,0x1.aaaaacp-1f)==0);
    for(unsigned a=0;a<256;++a)for(unsigned b=0;b<256;++b) {
        if(a==b)continue;
        // Visit both neighbors of one byte-dependent decision boundary for
        // every ordered pair. Other lanes check reversal and fades to zero.
        const int lo=int(std::min(a,b)),hi=int(std::max(a,b));
        const double half=lo+int((a+17*b)%unsigned(hi-lo))+.5;
        const float tie=float((half-a)/(double(b)-a));
        const std::uint32_t x=a|(b<<8)|(a<<16), y=b|(a<<8)|(b<<24);
        for(float t:{.5f,std::nextafter(tie,0.f),tie,std::nextafter(tie,1.f)}) {
            std::uint32_t expected=0;
            for(unsigned shift=0;shift<32;shift+=8) {
                const auto v=mix_component(float((x>>shift)&255),float((y>>shift)&255),t);
                expected|=std::uint32_t(std::lround(v))<<shift;
            }
            check(mix_tint(x,y,t)==expected);
        }
    }
}

static void held_basis_certificate() {
    // Translation must return the original basis verbatim, not its normalized
    // approximation. Compare admission to the original full decomposition,
    // also checking that a rejected transform holds the original position.
    const auto probe=[](Basis axes) {
        const auto expected=ps2::scene_camera::detail::scaled_basis(axes).has_value();
        auto a=basis_matrix(axes);a[3]={-3,0,9,1};
        auto b=a;b[3]={5,-4,1,1};
        TransformMotion motion;
        for(float t:{.25f,.5f,.75f}) {
            auto want=a;
            if(expected)want[3]=mix(a[3],b[3],t);
            const auto got=motion.at(a,b,t);
            check(!std::memcmp(&got,&want,sizeof got));
            check(motion.kind==(expected ? TransformMotion::Kind::translation : TransformMotion::Kind::cut));
        }
    };
    constexpr float sub=std::numeric_limits<float>::denorm_min(),max=std::numeric_limits<float>::max();
    for(float sx:{sub,-0x1p-100f,.125f,-2.f,max})for(float sy:{-sub,1.f,max})
        probe({{{0,sx,-0.f,-0.f},{sy,0,0,0},{0,0,-1,0}}});
    for(float bad:{0.f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()})
        probe({{{1,0,0,0},{0,1,0,0},{0,0,bad,0}}});
    probe({{{1,0,0,0},{0,1,0,1},{0,0,1,0}}});
    probe({{{1,2,0,0},{2,4,0,0},{0,0,1,0}}});
    // The true acceptance boundary depends on rounded normalized f32 entries;
    // a threshold on the original Gram alone is not an exact decision there.
    probe({{{-0x1.f09bcap-7f,-0x1.60aaf4p+1f,0x1.38bb26p+1f,0},
            {-0x1.daa704p-1f,0x1.157182p+0f,0x1.36add8p+0f,0},
            {0x1.e92fdap+0f,0x1.6ed9f8p-1f,0x1.a3c4b2p-1f,0}}});
    const auto edge=std::bit_cast<std::uint32_t>(.001f);
    for(int k=-32;k<=32;++k)for(float sz:{1.f,-1.f})for(float sign:{-1.f,1.f})
        probe({{{1,0,0,0},{sign*std::bit_cast<float>(std::uint32_t(edge+k)),1,0,0},{0,0,sz,0}}});
    for(float v:{.999f,1.f,1.001f})for(float h:{-.002f,-.0002f,0.f,.0002f,.002f})
        probe({{{3*v,4*v,0,0},{-4+3*h,3+4*h,0,0},{0,0,-2,0}}});
}

int main() {
    held_basis_certificate();
    attribute_rounding();
    tint_thresholds();
    rewind_held_key();
    check(phase({1,10},{1,20},15)==.5f);
    check(phase({1,0},{1,40'000'000},39'999'999)<1.f);
    check(phase({1,0},{1,40'000'000},40'000'000)==1.f);
    check(phase({1,10},{1,20},15,false)==0);
    check(phase({1,10},{2,20},15,false)==1);
    check(ps2::scene_source::source_time_ns(3,2)==1'500'000'000);
    const auto max=std::numeric_limits<float>::max();
    Vector x{-max,5,0,-1},y{max,1,-2,3};
    for(float t:{0.f,.25f,.5f,.75f,1.f})
        for(unsigned i=0;i<4;++i)check(mix(x,y,t)[i]==std::lerp(x[i],y[i],t));
    check(mix_tint(0,0xff00ff00,.5f)==0x80008000);
    Matrix a{{{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,0,1}}};
    Matrix b{{{0,1,0,0},{-1,0,0,0},{0,0,1,0},{8,0,0,1}}};
    TransformMotion curve;
    check(curve.at(a,b,0)==a && curve.at(a,b,1)==b);
    check(curve.kind==TransformMotion::Kind::unprepared);
    auto half=curve.at(a,b,.5f);
    TransformMotion prepared(a,b);
    check(prepared.rotating() && prepared.at(a,b,.5f)==half);
    check(!TransformMotion(a,a).rotating());
    check(std::abs(half[0][0]-std::sqrt(.5f))<1e-5f && half[3][0]==4);
    check(curve.at(a,b,.5f)==half);
    b[0]=b[1];
    check(TransformMotion{}.at(a,b,.5f)==a);
    Camera c{1,2,3,a,a,{a[0],a[1],a[2]},a[3],{0,0,1,0},{1,10}};
    Camera d=c;
    d.time.time_ns=20;
    d.sample++;
    d.eye[0]=8;
    d.view[3][0]=-8;
    using Segment=CameraInterval<>;
    auto first=std::make_shared<Segment>(c,d,false);
    check(first->sample(15).view[3][0]==-4);
    check(Segment(c,d,true).sample(15)==c);
    auto last=d;
    last.time.time_ns=30;
    CoefficientHistory<Segment> start(first,nullptr);
    CoefficientHistory<Segment> next(std::make_shared<Segment>(d,last,false),&start);
    check(next.segment_index(20)==0 && next.segment_index(21)==1);
    last.time.epoch++;
    CoefficientHistory<Segment> reset(std::make_shared<Segment>(d,last,false),&next);
    check(reset.held() && reset.segment_at(19).sample(19)==last);
    ParticleTurn arc;
    const auto turn=arc.sample({1,1,1,0},{3,5,0,1},.5f);
    check(turn[0]==2 && turn[1]==3 && std::abs(turn[2]-turn[3])<1e-5f);
}
