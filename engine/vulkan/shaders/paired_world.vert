#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_control_flow_attributes : require
#include "world_pose.glsl"
layout(std140,set=0,binding=2) uniform View { WorldView view; };
layout(std140,set=0,binding=9) uniform Model { uvec4 info; mat4 camera; mat4 normal; vec4 eye; vec4 fog; vec4 clip; vec4 gain; } model;
layout(std430,set=0,binding=10) readonly buffer LeftUv { uvec4 uv_left[]; };
layout(std430,set=0,binding=1) readonly buffer WorldLocal { vec4 world_local[]; };
layout(location=0) in uvec4 sources;
layout(location=1) in uvec4 material_color;
layout(location=2) in uvec4 texcoord_bits;
layout(location=3) in uvec4 data;
layout(location=0) noperspective out vec4 col;
layout(location=1) noperspective out vec3 st;
layout(location=3) flat out uint si;
layout(location=4) noperspective out float delta;
layout(location=7) flat out uint origin_plus_one;
layout(location=8) flat out vec4 bounds;
invariant gl_Position;

void main() {
    vec4 texcoord=uintBitsToFloat(texcoord_bits);
    world_view=view;
    mat4 chart=world_unlit_chart(model.camera);
    uint corner=data.y&3u;
    si=data.x;
    uint z,origin,maximum=sources.w;
    float inverse;
    uvec2 xy;
    if((data.y&64u)!=0u) {gl_Position=vec4(-2.0,-2.0,-1.0,1.0);return;}
    if((data.y&32u)!=0u) {
        vec3 source=world_local[sources[corner]].xyz;
        inverse=1.0/native_model_position(chart,source).w;
        xy=uvec2(data.z&65535u,data.z>>16u);z=data.w;origin=uint(texcoord.w);
    } else {
        ModelTriangle tri=project_model_triangle(chart,world_local[sources.x].xyz,
            world_local[sources.y].xyz,world_local[sources.z].xyz);
        if(!model_triangle_visible(model.clip,tri.x,tri.y,tri.w,(data.y&4u)!=0u,(data.y&8u)!=0u)) {
            gl_Position=vec4(-2.0,-2.0,-1.0,1.0);
            return;
        }
        xy=uvec2(ivec2(vec2(tri.x[corner],tri.y[corner])*16.0))&uvec2(65535u);
        precise vec3 zrow=tri.z;
        uvec3 codes=(uvec3(ivec3(max(zrow,vec3(0.0))*16.0))>>4u)&uvec3(0xffffffu);
        origin=codes.x;z=codes[corner];
        maximum=all(equal(codes,uvec3(origin))) ? min(origin,65535u) : 65535u;
        inverse=tri.inverse[corner];
    }
    precise vec2 logical=(vec2(xy)-view.xy_kind.xy)/16.0;
    precise vec2 screen=world_aperture(logical)/view.rect.xy;
    // Equal quantized corners have an exactly zero depth delta. Use the same
    // flat-triangle ceiling and raster margin as the ordinary model shader.
    // Read-only coverage writes min(source, previous), also below this bound.
    gl_Position=vec4(screen*2.0-vec2(1.0),(float(maximum)+32.0)*(1.0/16777216.0),1.0);
    origin_plus_one=origin+1u;delta=float(int(z)-int(origin));
    uvec4 rgba=(uvec4(material_color.x)>>uvec4(0,8,16,24))&uvec4(255);
    precise vec4 encoded=vec4(rgba)/255.0;
    col=(encoded*255.0)*view.tint;
    if((data.y&16u)!=0u) {
        uvec3 alpha=(uvec3(material_color.y)>>uvec3(0,8,16))&uvec3(255);
        precise vec3 stored=vec3(alpha)/255.0;
        stored=(stored*255.0)*view.tint.w;
        if(stored.x!=stored.y || stored.x!=stored.z)si|=0x40000000u;
    }
    precise vec3 sample_st=texcoord.xyz;
    if((data.y&256u)!=0u) {
        vec2 offset=model.eye.xy;
        if((model.info.w&0x80000000u)!=0u) {
            uvec2 v=uv_left[model.info.z].xy;offset=vec2(model_number(v.x),model_number(v.y));
        }
        sample_st.xy=sample_st.xy+offset;
    }
    sample_st=sample_st*inverse;
    st=vec3(sample_st.xy*view.uv_transform.xy+view.uv_transform.zw*sample_st.z,sample_st.z);
    vec2 extent=vec2(0);
    if((data.y&512u)!=0u) {
        uint size=material_color.z&65535u;extent=vec2(1e30)/vec2(1u<<(size&255u),1u<<(size>>8u));
        if((material_color.z&65536u)!=0u) {
            uint rgba=material_color.w;extent=vec2(-1.0-float(rgba&65535u),float(rgba>>16u));
        }
    }
    bounds=vec4(extent,65535.0,(si&0x40000000u)!=0u ? 0.0 : 0.001);
}
