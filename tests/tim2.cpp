#include "ps2/tim2.hpp"
#include "ps2/texture_atlas.hpp"
#include <cstring>
#include <stdexcept>

using namespace ps2;
static void check(bool ok) { if(!ok)throw std::runtime_error("texture transfer mismatch"); }
static void rejects(auto test) {
    try {test();} catch(const std::runtime_error &) {return;}
    throw std::runtime_error("invalid texture accepted");
}
int main() {
    static_assert(gs::image_bytes(3,3,gs::PSMT4HH)==5);
    static_assert(gs::image_bytes(3,3,gs::PSMCT24)==27);
    static_assert(gs::image_bytes(4096,1,gs::PSMT8)==0);
    static_assert(gs::image_bytes(1,1,gs::PSMZ32)==0 && gs::bits_per_sample(gs::PSMZ32)==32);
    static_assert(gs::tex0_image(17,8,gs::PSMT8)==((19ull<<20)|(5ull<<26)|(3ull<<30)));
    const auto colors=gs::csm1_indices(gs::PSMT8,16,16);
    check(colors[8]==16 && colors[16]==8 && colors[31]==31);
    check(gs::csm1_indices(gs::PSMT4,8,1).size()==8);
    rejects([]{gs::csm1_indices(gs::PSMT8,16,1);});

    // Extended alignment, a skipped picture and a padded first mip. No
    // metadata read may force observation of the deferred image payload.
    constexpr unsigned at=128+48,header=80,body=96+16,total=header+body+512;
    std::array<std::uint8_t,at+total> file{};
    const auto put=[&](unsigned pos,auto n){std::memcpy(file.data()+pos,&n,sizeof(n));};
    put(0,0x324d4954u);file[4]=4;file[5]=1;file[6]=2;file[128]=48;
    put(at,total);put(at+4,512u);put(at+8,body);file[at+12]=header;file[at+15]=1;
    file[at+17]=2;file[at+18]=0x81;file[at+19]=5;file[at+20]=file[at+22]=8;
    file[at+64]=96;
    const auto parse=[&] {
        return tim2::picture(file.size(),1,[&]<class T>(unsigned pos) {
            if(pos+sizeof(T)>at+header)throw std::logic_error("unexpected payload read");
            T n;std::memcpy(&n,file.data()+pos,sizeof(n));return n;
        });
    };
    const auto p=parse();
    check(p.offset==at && p.levels==2 && p.images[0].bytes==64 && p.images[1].bytes==16);
    check(p.images[1].offset==at+header+96 && p.palette_offset==at+header+body);
    check(p.palette_format==gs::PSMCT16 && p.palette_indices()[8]==8);
    file[at+18]=1;check(parse().palette_indices()==colors);
    file[at+18]=0x41;rejects(parse);file[at+18]=1;
    file[at+64]=97;rejects(parse);file[at+64]=96;
    put(at+4,511u);rejects(parse);put(at+4,512u);
    file[at+19]=4;file[at+18]=0x43;file[at+15]=0;file[at+14]=16;
    const auto partial=parse();
    check(partial.images[0].bytes==32 && partial.palette_indices().size()==8);
    file[at+18]=3;check(parse().palette_indices().size()==16);
    put(128,0xffffffffu);rejects(parse);

    using namespace texture_atlas;
    std::array<std::array<float,2>,4> uv{{{7,0},{3,0},{7,4},{3,4}}};
    const auto crop=[&]{return bounds({7,0,2,3},4,[&](unsigned i){return uv[i];});};
    check(crop()==std::array{2,0,7,3});
    uv[1]=uv[0];uv[2]=uv[3];check(!crop());
    std::array<std::uint32_t,8> pixels{0,0,0,0,0,0x00112233,0,0x80402010};
    const auto art=SparseRgba::prepare(2,1,2,pixels);
    check(art.texture_width()==8 && art.texture_height()==4 && art.raster_scale()==2);
    std::vector<std::uint8_t> expected(8*4*4);
    expected[36]=0x33;expected[37]=0x22;expected[38]=0x11;
    expected[44]=0x10;expected[45]=0x20;expected[46]=0x40;expected[47]=0x80;
    check(art.expand()==expected);
    rejects([&]{SparseRgba::prepare(2,1,0xffffffffu,pixels);});
}
