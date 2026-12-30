#include "native_atlas_pixels.hpp"
#include "native_atlas_apron.hpp"
#include "native_atlas_registration.hpp"
#include "native_atlas_cache.hpp"

#include <cassert>
#include <limits>
#include <memory>

using namespace ps2::renderer::gpu::hw::native_image;
using enum ps2::gs::Psm;

// Zero carries hidden RGB. Distinct indices above it name opaque grays.
static TextureLease indexed(unsigned format,unsigned w,unsigned h,auto sample) {
    auto t=std::make_shared<Texture>();
    t->width=w;t->height=h;
    t->images[0]=std::make_shared<Image>(capture_level({w,h,format},sample));
    auto p=std::make_shared<Palette>();
    p->valid=Palette::prefix(format==PSMT4 ? 16 : 256);
    for(unsigned i=1;i<256;++i)p->entries[i]=0x80000000u+i*0x010101u;
    p->entries[0]=0x00123456u;
    t->palette=p;
    return t;
}

static TextureLease repaint(const TextureLease &source,unsigned index,std::uint32_t color) {
    auto t=std::make_shared<Texture>(*source);
    auto p=std::make_shared<Palette>(*source->palette);
    p->entries[index]=color;
    t->palette=p;
    return t;
}

static unsigned pixel(const TextureLease &view,unsigned x,unsigned y) {
    assert(view && view->images[0]->format==PSMCT32 && x<view->width && y<view->height);
    return view->images[0]->sample(y*view->width+x);
}

static void admission() {
    const auto t=indexed(PSMT8,512,3,[](unsigned x,unsigned y){return x<2 && y<2 ? 200 : 0;});
    const AtlasCell full{0,0,511,2};
    assert(atlas_cell(t,full) && atlas_cell(t,{510,1,511,2}));
    const auto wide=indexed(PSMT8,513,2,[](unsigned,unsigned){return 1;});
    assert(!atlas_cell(wide,{0,0,512,1}));
    assert(!atlas_cell({},full) && !atlas_cell(t,{-1,0,2,2}));
    assert(!atlas_cell(t,{0,0,512,2}) && !atlas_cell(t,{0,0,1,3}));
    assert(!atlas_cell(t,{2,0,2,1}) && !atlas_cell(t,{0,0,1,0}));
    assert(atlas_classify(t,full)==AtlasFill::rectangle);
    assert(atlas_classify(t,{2,0,3,1})==AtlasFill::none);
    assert(atlas_classify(repaint(t,200,0x81000000),full)==AtlasFill::none);
    auto missing=std::make_shared<Texture>(*t);
    auto palette=std::make_shared<Palette>(*t->palette);
    palette->valid.reset(199);
    missing->palette=palette;
    assert(atlas_classify(missing,full)==AtlasFill::rectangle);
    palette=std::make_shared<Palette>(*palette);
    palette->valid.reset(200);
    missing->palette=palette;
    assert(atlas_classify(missing,full)==AtlasFill::none);

    assert(atlas_side(0,8,0,8,12,2,false)==-1);
    assert(atlas_side(0,8,4,-4,0,2,false)==0);
    assert(atlas_side(0,8,4,0,8,4,false)==1);
    assert(atlas_side(0,8,4,8,12,2,false)==2);
    assert(atlas_side(0,8,4,0,4,2,true)==1);
    assert(atlas_side(0,8,4,0,4,2,false)==-1);
    assert(atlas_side(0,8,4,8,13,2,true)==-1);
    assert(atlas_side(0,8,4,8.25f,12.25f,2,true)==-1);
    assert(atlas_side(0,8,4,8,std::numeric_limits<float>::infinity(),2,false)==-1);
}

static void packed_edge() {
    // At odd width the right edge alternates nibbles. Its last opaque
    // texel below the hole is isolated and must keep the original clamp.
    const AtlasCell cell{0,0,2,3};
    const auto source=indexed(PSMT4,3,4,[](unsigned x,unsigned y){return x==2 && y==2 ? 0 : 1;});
    const auto peer=indexed(PSMT4,3,4,[](unsigned x,unsigned y){return x==0 ? 8+y : 5;});
    const AtlasTile self{source,cell,atlas_classify(source,cell)};
    const AtlasTile right{peer,cell,atlas_classify(peer,cell)};
    assert(self.fill==AtlasFill::contour && right.fill==AtlasFill::rectangle);
    AtlasGrid grid{};
    grid[4]=&self;
    assert(!atlas_extend(grid));
    grid[5]=&right;
    const auto view=atlas_extend(grid);
    assert(view && view->width==5 && view->height==6);
    assert(pixel(view,4,1)==0x80080808 && pixel(view,4,2)==0x80090909);
    assert(pixel(view,4,3)==0x00123456 && pixel(view,4,4)==0x80010101);
    assert(pixel(view,3,1)==0x80010101 && source->images[0]->sample(2)==1);
}

static void corners_and_cache() {
    const AtlasCell cell{0,0,2,2};
    const auto page=indexed(PSMT8,3,3,[](unsigned,unsigned){return 240;});
    AtlasCache cache;
    const auto tile=[&](unsigned rgba) {
        const auto source=repaint(page,240,rgba);
        return AtlasTile{source,cell,cache.classify(source,cell)};
    };
    const auto self=tile(0x40010203),north=tile(0x80040506),east=tile(0x80070809);
    const auto a=tile(0x80112233),b=tile(0x80445566);
    assert(self.fill==AtlasFill::rectangle && a.fill==AtlasFill::rectangle);
    assert(cache.classify(repaint(page,240,0),cell)==AtlasFill::none);
    AtlasGrid grid{};
    grid[4]=&self;grid[2]=&a;
    assert(!cache.extend(grid)); // A diagonal by itself establishes no seam.
    grid[1]=&north;grid[5]=&east;
    const auto corner=[&](const AtlasTile &diagonal){grid[2]=&diagonal;return cache.extend(grid);};
    const auto first=corner(a),second=corner(b);
    assert(first && second && first!=second);
    assert(corner(a)==first && corner(b)==second);
    assert(pixel(first,4,0)==0x40112233 && pixel(second,4,0)==0x40445566);
    assert(pixel(first,2,0)==0x40040506 && pixel(first,4,2)==0x40070809);
    assert(pixel(first,3,1)==0x40010203 && pixel(first,0,4)==0x40010203);
    grid[2]=nullptr;
    assert(pixel(cache.extend(grid),4,0)==0x40070809);

    auto alias=std::make_shared<Texture>(*a.source);
    auto image=std::make_shared<Image>(*alias->images[0]);
    image->revision=publication_revision();
    alias->images[0]=image;
    const AtlasTile published{alias,cell,cache.classify(alias,cell)};
    assert(corner(published)==first);

    // A shorter page must not donate beyond the end of its common edge.
    const auto small=indexed(PSMT8,2,2,[](unsigned,unsigned){return 10;});
    const AtlasTile short_page{small,{0,0,1,1},AtlasFill::rectangle};
    grid={};grid[4]=&self;grid[5]=&short_page;
    const auto partial=cache.extend(grid);
    assert(pixel(partial,4,2)==0x400a0a0a && pixel(partial,4,3)==0x40010203);
}

static void registration() {
    // An asymmetric cutout with a hole, a painted strip on its left
    // and a clear separator. Its painting is one texel right and up.
    const auto painting=indexed(PSMT8,12,12,[](unsigned x,unsigned y){return 16+12*y+x;});
    const auto front=indexed(PSMT8,10,10,[](unsigned x,unsigned y) {
        if(x<1 || x>7 || y<2 || y>7 || (x==4 && y==4))return 0u;
        return 17+12*(y-1)+x;
    });
    const AtlasCell cell{2,2,7,7};
    assert(atlas_classify(front,cell)==AtlasFill::contour);
    AtlasRegistration registration;
    const auto match=registration.evaluate(front,painting,cell,{0,-2},{2,0});
    const AtlasOffset expected{1,-1};
    assert(match.shift==expected && match.view);
    assert(match.view->width==8 && match.view->height==8);
    assert(pixel(match.view,0,1)==0x801e1e1e && pixel(match.view,1,1)==0x801f1f1f);
    assert(pixel(match.view,3,3)==0x00123456);
    assert(registration.evaluate(front,painting,cell,{0,-2},{2,0}).view==match.view);
    assert(!registration.evaluate(front,painting,cell,{0,0},{2,2}).shift);
    const AtlasRect background{0,0,12,12};
    const auto aligned=registration.align(front,painting,cell,background,{6,6},{3.125,0.875});
    const std::array<float,2> correction{-0.125f,0.125f};
    assert(aligned && aligned->view && aligned->correction==correction);
    assert(aligned->view->images[0]->pixels->samples==match.view->images[0]->pixels->samples);
    const auto exact=registration.align(front,painting,cell,background,{6,6},{3,1});
    assert(exact && exact->view==match.view);
    assert(!registration.align(front,painting,cell,background,{6,5},{3,1}));
    assert(!registration.align(front,painting,cell,background,{6,6},{3,1e15}));
    assert(!registration.align(front,painting,cell,background,{6,6},{3,std::numeric_limits<double>::quiet_NaN()}));
    assert(!registration.evaluate(front,painting,cell,{0,0},{std::numeric_limits<int>::max(),1}).shift);
    const auto flat=indexed(PSMT8,10,10,[](unsigned,unsigned){return 7;});
    assert(!registration.evaluate(flat,flat,cell,{0,0},{0,0}).shift);
}

static void competing_neighbors() {
    const auto page=indexed(PSMT8,4,4,[](unsigned,unsigned){return 1u;});
    AtlasCache cache;
    auto center=cache.tile(page,{0,0,3,3});
    auto east=cache.tile(repaint(page,1,0x80123456),{0,0,3,3});
    auto north=cache.tile(repaint(page,1,0x80654321),{0,0,3,3});
    auto duplicate=cache.tile(page,{0,0,3,3});
    const AtlasRect here{0,0,4,4},right{4,0,8,4};
    AtlasNeighbors grid(cache,center,here);
    assert(grid.consider(east,right) && grid.consider(north,{0,-4,4,0}));
    const auto two=grid.resolve();
    assert(pixel(two,5,2)==0x80123456 && pixel(two,2,0)==0x80654321);
    assert(grid.consider(duplicate,right));
    const auto one=grid.resolve();
    assert(pixel(one,5,2)==0x80010101 && pixel(one,2,0)==0x80654321);
    assert(!grid.consider(duplicate,here) && !grid.resolve());
}

int main() {
    competing_neighbors();
    admission();
    packed_edge();
    corners_and_cache();
    registration();
}
