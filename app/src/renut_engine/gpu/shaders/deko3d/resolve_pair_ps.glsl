#version 460
// fnxf_xiii-dk ubo=0x20 ssbo=0x0 tex=1
// perf/exact-cpu (2026-12-29, fnxf_xiii_deko3d_resolve_pairs): resolve_copy_ms_ps for samples 0 and 1 of a 2x target at once,
// each into a target of its own.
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


layout(location = 0) out vec4 out_var_SV_Target0;
layout(location = 1) out vec4 out_var_SV_Target1;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy) + ivec2(g_Push.translate);
    uint texture_slot = g_Push.textureIndex;
    // (resolve_copy_ms_ps's texel of a sample, with its 2 samples and its table 1347481156)
    out_var_SV_Target0 = texelFetch(sampler2D(uvec2(texture_slot, 0u)), ivec2((at.x << 1) + int((1347481156u >> 0u) & 3u), at.y + int((1347481156u >> 16u) & 3u)), 0);
    out_var_SV_Target1 = texelFetch(sampler2D(uvec2(texture_slot, 0u)), ivec2((at.x << 1) + int((1347481156u >> 2u) & 3u), at.y + int((1347481156u >> 18u) & 3u)), 0);
}
