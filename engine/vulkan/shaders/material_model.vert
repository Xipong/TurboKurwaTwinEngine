#version 450
#extension GL_GOOGLE_include_directive : require
#include "material_vertex.glsl"
#include "native_model.glsl"
layout(location=0) in vec3 local_position;
layout(location=1) in vec2 uv;
layout(location=2) in uvec4 color;
struct Transform {mat4 object_to_clip; vec4 viewport; vec4 depth;};
layout(std140,set=2,binding=0) uniform ModelState {
    Transform left, right;
    float sample_time, x_divisor;
    vec2 uv_scale;
    vec2 rgb;
    vec2 alpha;
} model;

// Correct the residual of hardware division before comparing coplanar
// decals against the depth attachment or testing a projected edge.
float quotient(float numerator,float divisor) {
    precise float q=numerator/divisor;
    precise float residual=fma(-q,divisor,numerator);
    precise float result=fma(residual,1./divisor,q);
    return result;
}

// Apply the viewport and horizontal adjustment in order at both endpoints.
// Folding either into the matrix changes rounding along shared edges.
vec4 project(Transform pose) {
    precise vec4 p=native_model_position(pose.object_to_clip,local_position);
    precise vec2 xy=p.xy*pose.viewport.xy+p.w*pose.viewport.zw;
    if(pose.depth.w!=0.)xy.x+=pose.depth.w*p.w;
    if(model.x_divisor!=1.)xy.x=quotient(xy.x,model.x_divisor);
    precise float numerator=p.z*pose.depth.x+p.w*pose.depth.y;
    return vec4(xy,quotient(numerator,pose.depth.z),p.w);
}
void main() {
    precise vec4 position=project(model.left);
    float t=model.sample_time;
    if(t>0.) {
        precise vec4 b=project(model.right);
        // Match std::lerp at zero crossings as well as within a half-space.
        bvec4 crosses=notEqual(greaterThan(position,vec4(0)),greaterThan(b,vec4(0)));
        for(int i=0;i<4;i++) {
            if(position[i]==b[i])continue;
            if(crosses[i] || position[i]==0. || b[i]==0.)position[i]=t*b[i]+(1.-t)*position[i];
            else position[i]=position[i]+t*(b[i]-position[i]);
        }
    }
    precise vec2 texcoord=uv*model.uv_scale;
    precise vec3 tint=vec3(color.rgb)*model.rgb.x+model.rgb.y;
    precise float opacity=min(1.,float(color.a)*model.alpha.x+model.alpha.y);
    emit_vertex(position,texcoord,vec4(tint,opacity),uint(gl_InstanceIndex));
}
