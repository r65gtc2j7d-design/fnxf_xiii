#version 460
// fnxf_xiii-dk ubo=0x20 ssbo=0x0 tex=1
// perf/exact-cpu (2026-12-31, fnxf_xiii_frame_generation): the finished picture kept before the interface is drawn over it, as it
// is. Written for FNXF_XIII.
#extension GL_ARB_bindless_texture : require

layout(std140, binding = 5) uniform type_ConstantBuffer_UtilityPush
{
    vec2 scale;
    vec2 translate;
    uint textureIndex;
    uint samplerIndex;
    float param0;
    float param1;
} g_Push;

layout(location = 0) out vec4 oColor;

#define TEX(i) sampler2D(uvec2(i, 0u))

void main()
{
    oColor = texelFetch(TEX(g_Push.textureIndex), ivec2(gl_FragCoord.xy), 0);
}
