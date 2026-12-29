#include "ps2/effect_projection.hpp"
#include "render/gpu/raster_projection.hpp"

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

int main() {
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
