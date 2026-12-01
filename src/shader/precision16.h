// Half precision helpers for shaders that ship an FP16 variant.
// build_shaders.sh compiles opt in shaders a second time with VKB_FP16 defined. Without it every
// type and literal below is plain float, so the FP32 variant is the exact same code as before.
// RDNA and later only gain from packed pairs (vec2/vec4 work); scalar half runs at FP32 rate, and
// every float <-> half conversion costs an ALU op, so convert once and stay in half for a whole block.
#ifndef VKB_PRECISION16_H
#define VKB_PRECISION16_H

#ifdef VKB_FP16
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#define hfloat float16_t
#define hvec2  f16vec2
#define hvec3  f16vec3
#define hvec4  f16vec4
// A float literal mixed with half math promotes the expression to float; wrap literals in H().
#define H(x) float16_t(x)
#else
#define hfloat float
#define hvec2  vec2
#define hvec3  vec3
#define hvec4  vec4
#define H(x) (x)
#endif

#endif
