#include "native_model_projection.hpp"
#include "ps2/camera_pose.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>

namespace {
using ps2::mesh::ModelVertex;
using ps2::mesh::StripFaces;
using ps2::renderer::gpu::hw::NativeModelProjection;
using namespace ps2::scene_source;
using at1::vulkan_scene::ModelTransform;

void check(bool value, const char *why) {
    if (!value) throw std::runtime_error(why);
}

ModelTransform identity() {
    ModelTransform pose{};
    for (unsigned i=0; i<4; ++i) pose.matrix[i][i]=1;
    pose.viewport={1,1,0,0};
    pose.depth={1,0,1,0};
    return pose;
}

void products() {
    constexpr auto vertex=ModelVertex::from_words({0x80000000u,0x3f800000u,0x40000000u,0,0x3f000000u,0x80402010u});
    static_assert(std::bit_cast<std::uint32_t>(vertex.x)==0x80000000u && vertex.y==1 && vertex.z==2 &&
                  vertex.u==0 && vertex.v==.5f && vertex.r==16 && vertex.g==32 && vertex.b==64 && vertex.a==128);
    // The second product rounds to one. A fused add leaves -2^-46.
    const Matrix m{{{-1,-0.f,-2,0},{1.f+0x1p-23f,-0.f,3,0},{0,-0.f,-4,0},{0,-0.f,-1,1}}};
    const Vector v{1,1.f-0x1p-23f,1,1};
    const ClipTransform transform(m);
    const auto first=transform.multiply_first(v);
    check(first[0]==0 && std::signbit(first[1]),"ordered f32 product");
    check(!std::signbit(transform.multiply(v)[1]),"positive zero accumulator");
    check(transform.magnitude({1,-2,3,-4})[2]==24,"magnitude product");
    check(transform.point(v[0],v[1],v[2])==first,"affine translation");
    const auto batch=transform.points({v[0],0,0,0},{v[1],0,0,0},{v[2],0,0,0});
    check(batch.x[0]==0 && std::signbit(batch.y[0]),"batched projection rounding");
    const auto composed=ps2::scene_camera::multiply(m,Matrix{v,v,v,v});
    for (const auto &column:composed)
        check(column==first && std::signbit(column[1]),"camera product");
}

ModelVertex point(float x, float y, float z) {
    return {x,y,z,0,0,0,0,0,0};
}

void visibility() {
    StripFaces one;
    check(one.append(3),"one triangle");
    auto pose=identity();
    using Triangle=std::array<ModelVertex,3>;
    const auto visible=[&](Triangle v) {
        return NativeModelProjection(v,pose).visible_faces(one,0)!=0;
    };
    check(visible({{point(-1,-1,0),point(1,-1,1),point(0,1,1)}}),"closed clip planes");
    check(!visible({{point(0,0,-1),point(0,0,-2),point(0,0,-3)}}),"near");
    check(!visible({{point(0,0,2),point(0,0,3),point(0,0,4)}}),"far");
    check(visible({{point(0,0,-1),point(0,0,3),point(0,0,4)}}),"mixed depth");

    // Input Z now supplies W. The first point behind the eye is outside
    // both X and both Y planes. No division by W precedes the test.
    pose.matrix[2][3]=1;
    pose.matrix[3][3]=0;
    pose.depth[0]=0;
    for (float side:{-2.f,2.f}) {
        check(!visible({{point(0,0,-1),point(side,0,1),point(side,1,1)}}),"negative W horizontal");
        check(!visible({{point(0,0,-1),point(0,side,1),point(1,side,1)}}),"negative W vertical");
        check(visible({{point(0,0,0),point(side,0,1),point(side,1,1)}}),"eye plane");
        check(visible({{point(0,0,-1),point(side,0,1),point(-side,1,1)}}),"no common plane");
    }
}

void certified_winding() {
    StripFaces one;
    check(one.append(3),"winding fixture");
    const std::array<ModelVertex,3> triangle{{point(-.75f,-.75f,.5f),
        point(.75f,-.75f,.5f),point(-.75f,.75f,.5f)}};
    // Homogeneous scaling does not change screen coverage or orientation.
    // The old f32 determinant disappears at 2^-60 and overflows at 2^60.
    for(float scale:{1.f,0x1p-60f,0x1p60f}) {
        auto pose=identity();
        for(unsigned i=0;i<4;++i)pose.matrix[i][i]=scale;
        NativeModelProjection projected(triangle,pose);
        check(projected.visible_faces(one,1)==4,"scaled front face");
        check(projected.visible_faces(one,-1)==0,"scaled back face");
        check(projected.visible_faces(one,0)==4,"scaled two-sided face");
        projected.adjust_x(1,2);
        check(projected.visible_faces(one,1)==4,"scaled layout preserves winding");
    }
    // The exact area is -2^-46; the rounded binary32 products cancel.
    constexpr float e=0x1p-23f;
    const std::array<ModelVertex,3> near{{point(0,0,0),point(1,1-e,0),point(1-e,1-2*e,0)}};
    check(NativeModelProjection(near,identity()).visible_faces(one,-1)==4,"f32 cancellation");
    check(NativeModelProjection(near,identity()).visible_faces(one,1)==0,"f32 cancellation opposite");
    // The integer homogeneous determinant is exactly +1. Multiplying
    // each component by 2^-23 gives +2^-69; an ordinary f64 six-term sum
    // can report the opposite sign. This exercises the expansion tier.
    const auto fixed=[](int x,int y,int w){return point(x*0x1p-23f,y*0x1p-23f,w*0x1p-23f);};
    std::array<ModelVertex,3> exact{{fixed(585139,422326,7308099),
        fixed(643495,464445,8036939),fixed(596379,430435,7448460)}};
    auto pose=identity();
    pose.matrix[2][3]=1;
    pose.matrix[3][3]=0;
    pose.depth[0]=0;
    check(NativeModelProjection(exact,pose).visible_faces(one,1)==4,"f64 cancellation");
    check(NativeModelProjection(exact,pose).visible_faces(one,-1)==0,"f64 cancellation opposite");
    std::swap(exact[0],exact[1]);
    check(NativeModelProjection(exact,pose).visible_faces(one,-1)==4,"exact reversed winding");
    exact[0]=exact[1];
    check(NativeModelProjection(exact,pose).visible_faces(one,1)==0 &&
          NativeModelProjection(exact,pose).visible_faces(one,-1)==0,"exact degenerate");
}

void strips() {
    StripFaces faces;
    check(faces.append(3) && faces.append(4),"restart");
    const std::array<ModelVertex,7> vertices{{
        point(-1,-1,0),point(1,-1,0),point(-1,1,0),
        point(-1,-1,0),point(1,-1,0),point(-1,1,0),point(1,1,0)
    }};
    NativeModelProjection projection(vertices,identity());
    check(projection.visible_faces(faces,1)==0x64,"restart resets winding");
    check(!projection.visible_faces(faces,-1),"back faces");
    auto pose=identity();
    pose.viewport[0]=0;
    const NativeModelProjection flat(vertices,pose);
    check(!flat.visible_faces(faces,1) && flat.visible_faces(faces,0)==0x64,"degenerate faces");

    projection.adjust_x(3,1);
    check(!projection.visible_faces(faces,0),"post-layout rejection");
    projection.adjust_x(0,4);
    check(projection.visible_faces(faces,0)==0x64,"post-layout admission");
    pose=identity();
    pose.depth[3]=3;
    const NativeModelProjection combined(vertices,pose,4);
    check(std::ranges::equal(projection.points(),combined.points()),"shift before division");

    std::array<ModelVertex,65> full{};
    StripFaces last;
    check(last.append(64),"full strip");
    // Every triangle in a zigzag has the same facing after parity correction.
    // Reject exactly one triplet at each SIMD alignment, including bit 63.
    for (unsigned i=0; i<64; ++i) full[i]=point(float(i)/64.f,(i&1u) ? .5f : -.5f,0);
    for (unsigned i=2; i<64; ++i) {
        full[i-2].z=full[i-1].z=full[i].z=2;
        const NativeModelProjection batch(std::span(full).first<64>(),identity());
        const auto expected=~(std::uint64_t{3} | (std::uint64_t{1}<<i));
        check(batch.visible_faces(last,-1)==expected,"visibility across batches");
        full[i-2].z=full[i-1].z=full[i].z=0;
    }
    bool rejected=false;
    try { (void)NativeModelProjection(full,identity()); }
    catch (const std::invalid_argument &) { rejected=true; }
    check(rejected,"strip size validation");
    rejected=false;
    try { (void)projection.visible_faces(last,0); }
    catch (const std::invalid_argument &) { rejected=true; }
    check(rejected,"index range validation");
}
} // namespace

int main() {
    products();
    visibility();
    certified_winding();
    strips();
}
