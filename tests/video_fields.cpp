#include "ps2/video_fields.hpp"
#include <cstdio>
#include <stdexcept>

namespace {
using ps2::native_video::MotionAdaptiveFields;
using Pixels=std::vector<std::uint32_t>;

void check(bool ok,const char *reason) {
    if(!ok)throw std::runtime_error(reason);
}

void boundaries() {
    MotionAdaptiveFields<1,2> fields;
    Pixels frame;
    constexpr auto a=0xff0102ffu,b=0x007ffc00u,mid=0x7f407f7fu;
    const auto pixel=[](auto,auto y) { return y ? b : a; };
    fields.decode({1,false,0},pixel,frame);
    check(frame==Pixels{a,mid,b,b},"even border or per-channel rounding");
    fields.decode({2,true,0},pixel,frame);
    check(frame==Pixels{a,a,mid,b},"odd border or per-channel rounding");
    MotionAdaptiveFields<1,1> single;
    single.decode({1,true,1},pixel,frame);
    check(frame==Pixels{a,a},"single row");
}

void motion() {
    MotionAdaptiveFields<4,2> fields;
    Pixels frame;
    const auto even=[](auto,auto y){return y ? 60u : 20u;};
    const auto odd=[](auto,auto y){return y ? 180u : 120u;};
    fields.decode({1,false,5},even,frame);
    fields.decode({2,true,5},odd,frame);
    fields.decode({3,false,5},even,frame);
    check(frame[4]==40 && frame[12]==60,"weaving before both comparisons");
    fields.decode({4,true,5},[](auto x,auto y) {
        constexpr unsigned delta[]={10,11,11<<8,11<<16};
        return y ? 180u : 120u+delta[x];
    },frame);
    // Difference ten is still. Eleven in any RGB channel breaks weaving
    // above and below that pixel without affecting adjacent columns.
    check(frame==Pixels{20,131,120+(11<<8),120+(11<<16),
                       130,131,120+(11<<8),120+(11<<16),
                       60,155,150+(5<<8),150+(5<<16),
                       180,180,180,180},"motion mask or same-parity comparison");
    fields.decode({5,false,5},even,frame);
    check(frame[4]==130 && frame[5]==40 && frame[12]==180 && frame[13]==180,
          "previous field motion was ignored");
}

void continuity() {
    using Fields=MotionAdaptiveFields<1,1>;
    constexpr std::uint64_t source=77,alternate=source|(1ull<<34);
    Fields fields;
    Pixels frame;
    const auto draw=[&](Fields::Key key) {
        fields.decode(key,[&](auto,auto){return key.odd ? 20u : 40u;},frame);
    };
    check(!fields.current({0,false,0}),"empty field cache");
    for(auto reset:{Fields::Key{6,false,source},Fields::Key{5,true,source},
                    Fields::Key{5,false,alternate},Fields::Key{5,false,source+1}}) {
        for(unsigned i=1;i<=4;++i)draw({i,i%2==0,source});
        check(fields.current({4,true,source}) && !fields.current({4,true,alternate}) &&
              !fields.current({4,false,source}) && !fields.current({3,true,source}),"stale field identity");
        check(frame==Pixels{40,20},"stationary row not restored");
        draw(reset);
        check(frame[0]==frame[1],"history crossed a gap, parity repeat or source change");
    }
}
} // namespace

int main() try {
    boundaries();
    motion();
    continuity();
    std::puts("PASS field boundaries, motion and source continuity");
    return 0;
} catch(const std::exception &error) {
    std::fprintf(stderr,"%s\n",error.what());
    return 1;
}
