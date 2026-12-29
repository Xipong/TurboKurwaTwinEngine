#include "ps2/visual_timeline.hpp"
#include "visual_clock.hpp"
#include <chrono>
#include <type_traits>

using namespace ps2::visual_state;
using ps2::scene_source::source_time_ns;
using host_presentation::VisualClock;

struct Segment {
    VisualTime begin,end;
};
using History=CoefficientHistory<Segment>;
static auto key(std::int64_t start,std::int64_t end,std::uint64_t epoch=1) {
    return std::make_shared<const Segment>(Segment{{epoch,start},{epoch,end}});
}

int main() {
    static_assert(std::is_same_v<VisualClock::Sample,VisualTime>);
    if(source_time_ns(294912000/60,294912000)!=16'666'666 ||
       source_time_ns(294912000,294912000)!=1'000'000'000 ||
       source_time_ns(UINT64_MAX,294912000)!=-1 || source_time_ns(1,0)!=-1)return 1;

    // A PAL pair spanning two ticks must not switch to the next picture
    // one nanosecond early, even though its float fraction rounds to 1.
    const VisualTime a{1,0},b{1,40'000'000};
    if(phase(a,b,39'999'999)>=1 || phase(a,b,40'000'000)!=1)return 2;
    if(phase(a,b,-1)!=0 || phase(a,b,0)!=0 || phase(a,b,20'000'000)!=.5f)return 3;
    if(phase(a,b,39'999'999,false)!=0 || phase(a,b,40'000'000,false)!=1)return 4;
    if(phase(a,{2,40'000'000},1)!=1 || phase(b,a,0,false)!=1 ||
       phase(a,a,0)!=1 || phase({},b,0)!=1)return 5;

    History h0(key(0,0),nullptr,30);
    History h1(key(0,10),&h0,30);
    History h2(key(10,20),&h1,30);
    History h3(key(20,30),&h2,30);
    History h4(key(30,40),&h3,30);
    if(!h0.held() || h3.held() || h3.view().size()!=4 || h4.view().size()!=4 ||
       h4.view().front()!=h1.last_segment() || h3.view().front()!=h0.last_segment())return 6;
    if(h4.leaf_at(20)!=h2.last_segment() || h4.leaf_at(21)!=h3.last_segment() ||
       h4.leaf_at(99)!=h4.last_segment() || h4.covers(-1) || !h4.covers(0))return 7;
    History replace(key(30,40),&h4,30);
    if(replace.view().size()!=4 || replace.last_segment()==h4.last_segment())return 8;
    History reset(key(50,50,2),&replace,30);
    History rewind(key(30,30,2),&reset,30);
    if(!reset.held() || reset.covers(49) || !rewind.held() || !rewind.covers(30))return 9;
}
