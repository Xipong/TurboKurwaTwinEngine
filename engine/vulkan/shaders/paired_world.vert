#version 450
#extension GL_GOOGLE_include_directive : require
#include "world_model.glsl"
layout(std140,set=0,binding=2) uniform View { WorldView view; };
layout(location=0) in uvec4 sources;
layout(location=1) in uvec4 data;
layout(location=0) noperspective out vec4 col;
layout(location=1) noperspective out vec3 st;
layout(location=3) flat out uint si;
layout(location=4) noperspective out float delta;
layout(location=7) flat out uint origin_plus_one;
layout(location=8) flat out vec4 bounds;
invariant gl_Position;

void main() {
    world_view=view;
    si=data.x;
    UnlitCorner sample_vertex;
    if(!unlit_corner(sources.xyz,sources.w,data.y&3u,(data.y&8u)!=0u,
            (data.y&4u)!=0u,(data.y&16u)!=0u,sample_vertex)) {
        gl_Position=vec4(-2.0,-2.0,-1.0,1.0);
        return;
    }
    precise vec2 screen=sample_vertex.position/view.rect.xy;
    uvec3 codes=sample_vertex.codes;
    uint maximum=all(equal(codes,uvec3(codes.x))) ? min(codes.x,65535u) : 65535u;
    gl_Position=vec4(screen*2.0-vec2(1.0),(float(maximum)+32.0)*(1.0/16777216.0),1.0);
    origin_plus_one=codes.x+1u;
    delta=sample_vertex.delta;
    col=sample_vertex.color;
    st=sample_vertex.st;
    if(sample_vertex.truncate_alpha)si|=0x40000000u;
    vec2 extent=vec2(0);
    if((data.y&32u)!=0u) {
        uint size=data.z&65535u;extent=vec2(1e30)/vec2(1u<<(size&255u),1u<<(size>>8u));
        if((data.z&65536u)!=0u) {
            uint rgba=data.w;extent=vec2(-1.0-float(rgba&65535u),float(rgba>>16u));
        }
    }
    bounds=vec4(extent,65535.0,(si&0x40000000u)!=0u ? 0.0 : 0.001);
}
