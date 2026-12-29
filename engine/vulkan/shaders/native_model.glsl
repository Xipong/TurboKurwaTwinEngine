#ifndef AT1_NATIVE_MODEL_GLSL
#define AT1_NATIVE_MODEL_GLSL

// One object-space point, with an implicit homogeneous 1. Both fixed-pipeline
// vertex fetch and indexed storage-buffer fetch use this exact product. Keep
// the order and rounding of the column operations, including the final add.
vec4 native_model_position(mat4 chart, vec3 point) {
    precise vec4 clip=chart[0]*point.x;
    clip=clip+chart[1]*point.y;
    clip=clip+chart[2]*point.z;
    clip=clip+chart[3];
    return clip;
}

#endif
