// Both consumers address the same GS texel lattice. Raster material alpha
// gates use precise arithmetic; CT24 keeps its existing contraction policy.
vec4 decoded_tap(ivec2 xy, uint mip, ivec2 extent) {
    return roundEven(texelFetch(decoded_tex,clamp(xy,ivec2(0),extent-1),int(mip))*255.0);
}

vec4 decoded_bilinear(vec4 a, vec4 b, vec4 c, vec4 d, vec2 f, bool cutout) {
    // Exclude only the RGB of fully transparent taps. Keep the original
    // alpha interpolation for modulation and AREF, including soft edges.
    // Normalize by *spatial* support, not alpha: two nonzero neighbors
    // retain their authored straight-color interpolation even on a fringe.
    AT1_DECODED_PRECISION float support=128.0;
    bool edge=false;
    bool signed_edge=false;
    if(cutout) {
        vec4 alpha=vec4(a.a,b.a,c.a,d.a);
        bvec4 clear=equal(alpha,vec4(0.0));
        edge=any(clear) && all(lessThanEqual(alpha,vec4(128.0)));
        signed_edge=any(clear) && !edge;
        if(edge) {
            AT1_DECODED_PRECISION vec4 mask=mix(vec4(128.0),vec4(0.0),clear);
            AT1_DECODED_PRECISION float upper=mask.x+(mask.y-mask.x)*f.x;
            AT1_DECODED_PRECISION float lower=mask.z+(mask.w-mask.z)*f.x;
            support=upper+(lower-upper)*f.y;
            if(clear.x) a.rgb=vec3(0);
            if(clear.y) b.rgb=vec3(0);
            if(clear.z) c.rgb=vec3(0);
            if(clear.w) d.rgb=vec3(0);
        }
    }
    AT1_DECODED_PRECISION vec4 top=a+(b-a)*f.x;
    AT1_DECODED_PRECISION vec4 bottom=c+(d-c)*f.x;
    AT1_DECODED_PRECISION vec4 value=top+(bottom-top)*f.y;
    if(edge && value.a>=0.5 && support>0.0) value.rgb*=128.0/support;
    // Signed-alpha fringes retain straight RGB. Interpolated UVs can put
    // an exact half-byte just below the tie. Allow half a 16-bit fractional
    // step at RGB rounding only. Alpha still drives the original depth test.
    if(signed_edge) value.rgb+=0.5/65536.0;
    return value;
}

vec4 decoded_exact_linear(uint mip, vec2 uv, ivec2 size, uvec2 mode, uvec2 mn, uvec2 mx, ivec2 extent, bool cutout) {
    AT1_DECODED_PRECISION vec2 center=uv-0.5;
    ivec2 cell=ivec2(floor(center));
    AT1_DECODED_PRECISION vec2 f=center-vec2(cell);
    ivec2 a=cell, b=cell+1;
    if(all(equal(mode,uvec2(1)))) {
        // Both logical and physical clamps start at zero. Apply their
        // intersection once in decoded_tap instead of wrapping each tap.
        extent=min(extent,size);
    } else {
        a=ivec2(wrap_coord(a.x,size.x,mode.x,mn.x,mx.x),wrap_coord(a.y,size.y,mode.y,mn.y,mx.y));
        b=ivec2(wrap_coord(b.x,size.x,mode.x,mn.x,mx.x),wrap_coord(b.y,size.y,mode.y,mn.y,mx.y));
    }
    return decoded_bilinear(decoded_tap(a,mip,extent),decoded_tap(ivec2(b.x,a.y),mip,extent),
        decoded_tap(ivec2(a.x,b.y),mip,extent),decoded_tap(b,mip,extent),f,cutout);
}

vec4 decoded_linear(uint mip, vec2 uv, ivec2 size, uvec2 mode, uvec2 mn, uvec2 mx, bool exact) {
    ivec2 extent=textureSize(decoded_tex,int(mip));
    bvec2 region=equal(mode,uvec2(2));
    bool valid_region=(!region.x || (mn.x<=mx.x && mx.x<uint(size.x))) &&
                      (!region.y || (mn.y<=mx.y && mx.y<uint(size.y)));
    if(!exact && all(lessThan(mode,uvec2(3))) && valid_region && all(equal(extent,size))) {
        // Region clamp keeps both bilinear taps in the authored texel range.
        AT1_DECODED_PRECISION vec2 position=clamp(uv,mix(vec2(-1e30),vec2(mn)+0.5,region),
            mix(vec2(1e30),vec2(mx)+0.5,region));
        return textureLod(sampler2D(decoded_tex,decoded_sampler),position/vec2(size),float(mip))*255.0;
    }
    return decoded_exact_linear(mip,uv,size,mode,mn,mx,extent,false);
}
