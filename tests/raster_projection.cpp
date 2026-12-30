#include "ps2/effect_projection.hpp"
#include "render/gpu/raster_projection.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace ps2::renderer::gpu::hw::raster;
using ps2::mesh::Topology;

static void need(bool ok,const char *reason) {
    if(!ok) {
        std::fprintf(stderr,"%s\n",reason);
        std::exit(1);
    }
}

// Independent integer oracle for the rounded binary64 path in quantize_effect_clip.
// Reconstruct the binary64 reciprocal of a positive normal binary32
// denominator. The 77-bit numerator 2^76 is divided in two 64-bit steps.
// Each projected coordinate then shares this exact 53-bit significand.
static std::uint64_t reciprocal_significand(std::uint32_t mantissa) noexcept {
    constexpr auto numerator=1ull<<52;
    const auto tail=(numerator%mantissa)<<24;
    auto q=((numerator/mantissa)<<24)+tail/mantissa;
    const auto rem=tail%mantissa;
    if(rem*2>mantissa || (rem*2==mantissa && (q&1)))++q;
    return q;
}

// Exact truncation of the original rounded binary64 reciprocal/product of
// two normal binary32 operands, including nonintegral values adjacent to
// a large integer. Multiplication forms a 77-bit product in two limbs,
// rounds its significand ties-to-even, and applies the binary exponent.
// Keep the high bits to check overflows of the signed depth domain.
static std::uint64_t reference_ratio(float x,float w,unsigned fraction) noexcept {
    const auto a=std::bit_cast<std::uint32_t>(std::abs(x));
    const auto b=std::bit_cast<std::uint32_t>(w);
    if(!a)return 0;
    const auto mx=(a&0x7fffffu)|0x800000u,mw=(b&0x7fffffu)|0x800000u;
    const auto scale=int(a>>23)-int(b>>23)+int(fraction);
    if(mw==0x800000u) {
        const auto shift=scale-23;
        if(shift<=-32)return 0;
        return shift<0 ? mx>>(-shift) : std::uint64_t(mx)<<shift;
    }
    const auto r=reciprocal_significand(mw);
    const std::uint64_t bottom=(r&0xffffffffull)*mx,top=(r>>32)*mx;
    const std::uint64_t low=bottom+(top<<32),high=(top>>32)+std::uint64_t(low<bottom);
    const unsigned drop=high>=4096 ? 24u : 23u;
    auto sig=(low>>drop)|(high<<(64-drop));
    const auto rem=low&((1ull<<drop)-1),half=1ull<<(drop-1);
    if(rem>half || (rem==half && (sig&1)))++sig;
    const auto shift=scale-76+int(drop);
    if(shift<=-64)return 0;
    return shift<0 ? sig>>(-shift) : sig<<shift;
}

static void effect_ratios() {
    using ps2::screen_source::quantize_effect_clip;
    // Multiplying by the rounded reciprocal can land just below an integer.
    const auto boundary=quantize_effect_clip({49,49,49,49},false);
    need(boundary.valid && boundary.x==15 && boundary.y==15 && boundary.z==0,"rounded reciprocal at one");
    const auto check=[](float x,float w,unsigned shift) {
        const auto code=reference_ratio(x,w,shift);
        const auto depth=quantize_effect_clip({0,0,x,w},shift==4);
        need(depth.valid==(code<=INT32_MAX) && (!depth.valid || depth.z==code),"signed depth ratio");
        if(shift==4) {
            const auto xy=quantize_effect_clip({x,x,0,w},false);
            need(xy.valid==(code<=65535) && (!xy.valid || (xy.x==code && xy.y==code)),"12.4 XY ratio");
        }
    };
    for(unsigned w=1;w<2048;++w)for(unsigned n:{1u,2u,3u,7u,17u,100u,255u,512u,1023u,65535u})
        for(unsigned shift:{0u,4u})check(std::ldexp(float(w*n),-int(shift)),float(w),shift);
    std::uint32_t random=0x9e3779b9u;
    const auto next=[&] {random^=random<<13;random^=random>>17;random^=random<<5;return random;};
    for(unsigned i=0;i<200000;++i) {
        const auto w=std::ldexp(std::bit_cast<float>(0x3f800000u|(next()&0x7fffffu)),int(next()%61)-30);
        const auto x=std::ldexp(std::bit_cast<float>(0x3f800000u|(next()&0x7fffffu)),int(next()%80)-50+std::ilogb(w));
        for(unsigned shift:{0u,4u})check(x,w,shift);
    }
}

static void invariant_depth() {
    using namespace ps2::screen_source;
    EffectProjectionProgram program;
    for(bool fixed4:{false,true})for(float z:{1.5f,-1.5f,0x1p28f}) {
        const Vector point{2,3,z,1};
        program.prepare(0,identity_matrix,point,point,fixed4);
        need(program.prepared(0),"constant projection was not prepared");
        for(bool mode:{fixed4,!fixed4,fixed4})
            need(program.project(0,point,mode)==quantize_effect_clip(point,mode),"cached depth mode");
    }
}

static void screen_morph() {
    using namespace ps2::screen_source;
    need(morph_component(65535,0,0)==65535 && morph_component(65535,65535,32768)==65535,
         "maximum screen coordinate");
    need(morph_component(0,65535,32768)==32767 && morph_component(0,65535,65535)==65534 &&
         morph_component(0,65535,65536)==65535,"Q16 coordinate truncation and final key");
    constexpr auto a=0xff800100u,b=0x00ff0001u;
    need(morph_rgba(a,b,0)==a && morph_rgba(a,b,65536)==b,"Q16 color endpoints");
    need(morph_rgba(a,b,32767)==0x80bf0100u && morph_rgba(a,b,32768)==0x80c00101u &&
         morph_rgba(a,b,32769)==0x7fc00001u,"Q16 per-channel half-up rounding");
}

static void screen_primitives() {
    using namespace ps2::renderer::gpu::hw;
    const SceneOutput viewport{640,900,640,448,true,.75f};
    const std::uint32_t scissor[]{0,0,640,900};
    std::uint32_t destination[]{10,20,30,40};
    const auto box=[&]{return Rect{destination[0],destination[1],destination[2],destination[3]};};
    const auto render=[&](const ScenePrimitive &shape,bool full=false) {
        return primitive_destination(viewport,shape,full,scissor,destination);
    };
    constexpr auto all_y=447u<<16;
    ScenePrimitive p;
    p.geometry=ScenePrimitive::Rectangle{{32,112},{-16,-112}};
    need(render(p) && box()==Rect{91,0,14,226},"reversed sprite and exact 112*900/448");
    need(render(p,true) && box()==Rect{15,0,18,226},"physical viewport preserves the X origin");
    const auto prior=box();
    p.geometry=ScenePrimitive::Rectangle{{32,600},{40,20}};
    need(!render(p) && box()==prior,"a failed Y clip must not publish the X interval");
    p.geometry=ScenePrimitive::Rectangle{{16,20},{0,8}};
    need(!render(p),"empty sprite has no logical coverage");
    p.geometry=ScenePrimitive::Rectangle{{8.25f,40},{std::numeric_limits<float>::quiet_NaN(),10}};
    need(!render(p) && screen_rejection(viewport,p,all_y),"nonfinite sprite extent");
    p.geometry=ScenePrimitive::Rectangle{{-80,1},{5,2}};
    need(!screen_rejection(viewport,p,all_y) && screen_rejection(viewport,p,all_y|3),
         "wide visibility and exclusive vertical contact");
    need(ScenePrimitive::Rectangle::cells(7.25f,-2.75f)==std::pair{-2.f,8.f},"reversed GS cells");
    p.geometry=ScenePrimitive::Triangle{{{{0,4},{0,10},{0,15}}}};
    need(render(p) && destination[0]==79 && destination[2]==2 &&
         screen_rejection(viewport,p,all_y),"raster pad differs from positive visibility");
    p.geometry=ScenePrimitive::Triangle{{{{-192,1},{-114,8},{-108,5}}}};
    need(screen_rejection(viewport,p,all_y),"offscreen triangle");
    p.geometry=ScenePrimitive::Line{{9,1},{8,2},1};
    need(render(p,true) && box()==Rect{6,0,6,10} && screen_rejection(viewport,p,all_y),"line cell coverage");
    p.geometry=ScenePrimitive::Point{{8,0}};
    need(render(p,true) && box()==Rect{7,0,3,4},"point cell coverage");
    need(!ps2::source_geometry::HorizontalPlacement<640>{640,.75f,0}.snapshot(25,25),
         "zero-width UI copies stay empty");
    need(std::signbit(ps2::camera_projection::project_vertex_x(-0.f,640,1.f)),"unscaled vertex bits");
}

int main() {
    screen_primitives();
    effect_ratios();
    invariant_depth();
    screen_morph();
    RigidTriangleChart cache;
    auto camera=identity_matrix,local=identity_matrix;
    camera[0][0]=1.f+0x1p-23f;
    camera[1][0]=-1.f;
    local[0][0]=1.f-0x1p-23f;
    local[0][1]=1.f;
    const auto *product=cache.sample(camera,local);
    need(product && (*product)[0][0]==0.f,"matrix product rounds before the add");
    product=cache.sample(camera,local,true);
    need(product && (*product)[0]==local[0],"billboard preserves authored axes");
    camera[0][0]=0x1p-80f;
    need(!cache.sample(camera,local),"small product outside precise domain");
    product=cache.sample(camera,identity_matrix);
    need(product && (*product)[0][0]==0x1p-80f,"identity preserves small normal values");
    camera[0][0]=std::numeric_limits<float>::denorm_min();
    need(!cache.sample(camera,identity_matrix),"denormal camera coefficient");

    constexpr Viewport vp{{512,512},{1024,512},{1792*16,1792*16},.75f};
    constexpr Rect full{0,0,1024,512};
    constexpr Bounds box{{{-64,-64,0,1},{64,64,0,1}}};
    camera=identity_matrix;
    camera[3]={2048,2048,0,1};
    const Vector clip{1.f/256,1.f/256,1,.5f};
    const ModelTransform model{identity_matrix,camera,clip,true,true};
    const FieldTransform field{identity_matrix,camera,identity_matrix};
    need(vp.valid() && model.valid() && field.axis_aligned(),"bounded affine inputs");
    const auto bounds=Projection(camera).rigid_bounds(full,vp,box);
    need(bounds==Rect{412,188,200,136},"aperture, physical scale and conservative padding");
    need(Projection(field).rigid_bounds(full,vp,box)==bounds,"equivalent field projection");
    need(sample_bounds(full,vp,box,field,BoundsUse::visibility_test)==full,"corner visible");
    need(!sample_bounds({0,0,100,100},vp,box,field).area(),"separated field");
    need(Projection::outside_clipped_scissor(camera,clip,{0,0,100,100},vp,box),"clipped scissor");
    need(!Projection::outside_clipped_scissor(camera,clip,full,vp,box),"inside scissor");

    // Four source reads for two triangles. Odd strip winding is reversed.
    std::array<Vector,4> points{{box[0],{64,-64,0,1},{-64,64,0,1},box[1]}};
    unsigned reads=0;
    const auto position=[&](unsigned i){++reads;return points.at(i);};
    Projection projected(model);
    const auto a=projected.primitive(full,vp,Topology::strip,0,position);
    const auto b=projected.primitive(full,vp,Topology::strip,1,position);
    need(reads==4 && a.footprint.inside && b.footprint.inside,"shared strip vertices");
    need(a.footprint.xy[0].x==416 && a.footprint.xy[0].y==192,"physical XY");
    need(Projection::disjoint(a,b,position),"shared raster edge");
    need(!Projection::disjoint(a,a,position),"overlapping primitive");
    auto duplicate=b;
    duplicate.indices[0]=4;
    need(!Projection::disjoint(a,duplicate,[&](unsigned i) {
        return i==4 ? Vector{64,-64,1,1} : points.at(i);
    }),"equal XY cannot certify a shared edge when source Z differs");

    const auto shape=[&] {
        return Projection(model).primitive<true>(full,vp,Topology::triangles,0,position).footprint.bounds;
    };
    points[1][0]=129;
    need(!shape().area(),"one rejected endpoint removes a triangle");
    need(Projection::outside_model_clip(box,model,full,vp,std::span(points).first(3),true),
         "rejected middle point removes both lines");
    points[1][0]=128;
    need(shape()==full,"clip boundary uncertainty");
    need(!Projection::outside_model_clip(box,model,full,vp,std::span(points).first(3),true),
         "uncertain line endpoint preserves draw");
    camera[3][3]=-1;
    need(Projection::outside_model_clip(box,model,full,vp),"homogeneous W rejects the whole box");
    need(Projection(camera).rigid_bounds(full,vp,box)==full,"pole cannot narrow bounds");
    camera[3]={4096,2048,0,1};
    need(Projection(camera).rigid_bounds(full,vp,box)==full,"GS wrap cannot narrow bounds");
    const std::array<Vector,2> snapped{{{4096+2048,2048,0,1},{2048,2048,0,1}}};
    need(snapped_bounds(full,vp,snapped)==Rect{509,253,6,6},"wrapped GS subpixels");

    // CPU P*(V*p) can lose the entire quad while (P*V)*p remains visible.
    auto projection=identity_matrix;
    camera[3]={0x1p28f,0,0,1};
    projection[3][0]=-0x1p28f;
    constexpr Rect small{8,12,8,12};
    constexpr Viewport classic{{512,512},{512,512},{0,0},1};
    const Bounds quad{{{9,13,0,1},{15,23,0,1}}};
    need(sample_bounds(small,classic,quad,{identity_matrix,camera,projection})==small,
         "cancellation keeps the covered region");

    // Three isolated triangles followed by an overlapping pair. Stop at
    // the first failed submit so an ordered suffix cannot run on its own.
    const auto runs=[](unsigned i) {
        const auto x=64.f+std::min(i/3,2u)*128.f;
        return Vector{x+(i%3==1 ? 32.f : 0.f),64.f+(i%3==2 ? 32.f : 0.f),0,1};
    };
    constexpr Rect target{0,0,512,512};
    unsigned batches=0;
    need(Projection(identity_matrix).coverage_runs(target,classic,Topology::triangles,5,runs,
        [&](unsigned begin,unsigned end,bool paired) {
            return ++batches==1 ? begin==0 && end==3 && !paired : begin==3 && end==5 && paired;
        }) && batches==2,"ordered coverage ranges");
    batches=0;
    need(!Projection(identity_matrix).coverage_runs(target,classic,Topology::triangles,5,runs,
        [&](unsigned,unsigned,bool){++batches;return false;}) && batches==1,"stop on record failure");
    need(Projection(identity_matrix).triangle_bounds(target,classic,Topology::triangles,5,runs)==
         Rect{60,60,296,40},"projected writes include each run");

    struct XY {float x,y;};
    std::array<XY,3> tri{{{0,0},{100,0},{0,100}}};
    constexpr Rect corner{80,80,10,10},touch{51,51,10,10};
    bool clipped=false;
    need(ScreenExtent(tri).clip(corner,{1,1},&clipped)==corner && clipped,"overlapping AABB");
    need(outside_triangle_edges(std::span(tri),corner,{1,1}),"triangle misses scissor");
    std::swap(tri[0],tri[1]);
    need(outside_triangle_edges(std::span(tri),corner,{1,1}) &&
         !outside_triangle_edges(std::span(tri),touch,{1,1}),"winding and padded edge");
    need(ScreenExtent(tri).clip(target,{2,1},nullptr,1.5f)==Rect{2,0,202,101},"translation before scaling");
    tri[2].x=NAN;
    need(sampled_screen_bounds(tri,target,512,512,640,448)==target,"nonfinite screen extent");
    std::array<XY,6> cells{};
    cells[0]={.25f,1.5f};cells[4]={2.75f,3.75f};
    snap_screen_cells(std::span<XY>(cells),1024,512,512,512);
    need(cells[0].x==0 && cells[3].x==2.5f && cells[3].y==1 && cells[5].y==4,
         "half-pixel ties and shared corners");

    using namespace ps2::screen_source;
    EffectClipPair pair;
    pair.clip={Vector{10,20,0,1},Vector{40,60,0,2}};
    pair.code={{{160,320},{320,480}}};
    auto keys=perspective_keys(std::span(&pair,1));
    need(keys.has_value(),"rational perspective pair");
    const auto &key=keys->points[0];
    need(effect_rational_component(key.numerator[0],key.numerator[2],key.weights,32768)==266,
         "homogeneous interpolation");
    pair.clip[0][3]=2;
    need(!perspective_keys(std::span(&pair,1)),"constant W is affine");
    EffectPointCache point_cache;
    const auto point=point_cache.project(identity_matrix,pair.clip[1],true);
    need(point.valid && point.x==320 && point.y==480 && point.w==2 &&
         point_cache.project(identity_matrix,pair.clip[1],true)==point && point_cache.reused()==1,
         "quantized effect and cache");
    pair.clip[1][3]=0;
    need(!perspective_keys(std::span(&pair,1)) &&
         !point_cache.project(identity_matrix,pair.clip[1],true).valid,"zero W");
}
