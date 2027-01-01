#version 460
// fnxf_xiii-dk ubo=0x20 ssbo=0x0 tex=1
// perf/exact-cpu (2026-12-31, fnxf_xiii_diag_shadow_words_verify): at a random place of the shadow map a pixel, the nine point reads of
// the game's shadow filter against the four gathers of nx_shaders/shadow_gather.h, the same arithmetic. x: how many of the
// nine differ (/ 255); y: 1 where the nine are not all the same; z: 1 within 1/128 of a texel's border.
#extension GL_ARB_bindless_texture : require
#define dkh(t, s) uvec2(uint(t) | (uint(s) << 20u), 0u)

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

uint mixed(uint v)
{
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (v >> 22u) ^ v;
}

float point(vec2 uv, vec2 size, vec2 offset)
{
    return textureLod(sampler2D(dkh(g_Push.textureIndex, g_Push.samplerIndex)), uv + offset / size, 0.0).x;
}

vec4 gather(vec2 at, vec2 size)
{
    return textureGather(sampler2D(dkh(g_Push.textureIndex, g_Push.samplerIndex)), at / size);
}

void main()
{
    const uvec2 p = uvec2(gl_FragCoord.xy);
    const uint a = mixed(p.x + p.y * 256u + uint(g_Push.param0) * 65536u), b = mixed(a);
    const vec2 size = g_Push.scale;
    vec2 texel = vec2(4.0) + vec2(float(a >> 8u), float(b >> 8u)) / 16777216.0 * (size - 8.0);
    if ((b & 3u) == 0u)
        texel = floor(texel * 512.0) / 512.0;
    const vec2 uv = texel / size;
    float r[9];
    int bad = 0;
    bool same = true;
    for (int i = 0; i < 9; ++i)
    {
        r[i] = point(uv, size, vec2(float(i % 3), float(i / 3)) - 1.5);
        same = same && r[i] == r[0];
    }
    const vec2 c = floor(uv * size - 0.5 + 0.001953125);
    const vec4 g0 = gather(c, size), g1 = gather(c + vec2(1.0, 0.0), size);
    const vec4 g2 = gather(c + vec2(0.0, 1.0), size), g3 = gather(c + vec2(1.0, 1.0), size);
    const float g[9] = float[9](g0.w, g0.z, g1.z, g0.x, g0.y, g1.y, g2.x, g2.y, g3.y);
    for (int i = 0; i < 9; ++i)
        bad += g[i] != r[i] ? 1 : 0;
    const vec2 f = abs(fract(uv * size) - 0.5);
    out_var_SV_Target0 = vec4(float(bad) / 255.0, same ? 0.0 : 1.0, max(f.x, f.y) > 0.4921875 ? 1.0 : 0.0, 1.0);
}
