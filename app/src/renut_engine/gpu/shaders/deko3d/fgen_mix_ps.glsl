#version 460
// fnxf_xiii-dk ubo=0x20 ssbo=0x0 tex=1
// perf/exact-cpu (2026-12-31, fnxf_xiii_frame_generation): the image between the last frame and this one, from what
// fgen_aim_ps.glsl found for each 2x2 pixels. What the game draws over the finished picture (its interface) is this
// frame's, not moved: where the picture shown differs from the one before the interface, as AMD's FidelityFX frame
// interpolation does (HUD-less colour; MIT, Copyright (C) 2024 Advanced Micro Devices, Inc.).
#extension GL_ARB_bindless_texture : require

layout(std140, binding = 5) uniform type_ConstantBuffer_UtilityPush
{
    uint aimIndex;
    uint currentIndex;      // this frame before the interface
    uint previousIndex;     // the last frame before the interface
    uint presentIndex;      // this frame as shown
    vec2 pixel;             // 1 / the output's size
    uint steady;            // fnxf_xiii_frame_generation_steady: + 2 sharp
    float param1;           // 1: test view, what each pixel is made from
} g_Push;

layout(location = 0) out vec4 oColor;

#define TEX(i) sampler2D(uvec2(i, 0u))

// The colours there half way: this frame's and the last one's, moved.
vec3 Between(vec2 p, vec4 aim)
{
    vec2 v = 0.5 * aim.xy;
    return mix(textureLod(TEX(g_Push.currentIndex), p - v, 0.0).xyz, textureLod(TEX(g_Push.previousIndex), p + v, 0.0).xyz,
               aim.z - 2.0 * floor(aim.z * 0.5));
}

// This frame's colours at 'uv' by a Catmull-Rom filter (five filtered reads, its corners left out): the plain read half way
// between pixels is softer than the game's own images, and one in two softer shimmers.
vec3 Sharp(vec2 uv)
{
    vec2 size = 1.0 / g_Push.pixel;
    vec2 at = uv * size, centre = floor(at - 0.5) + 0.5, f = at - centre;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 p0 = (centre - 1.0) * g_Push.pixel, p3 = (centre + 2.0) * g_Push.pixel, p12 = (centre + w2 / w12) * g_Push.pixel;
    vec4 sum = vec4(textureLod(TEX(g_Push.currentIndex), p12, 0.0).xyz, 1.0) * (w12.x * w12.y);
    sum += vec4(textureLod(TEX(g_Push.currentIndex), vec2(p12.x, p0.y), 0.0).xyz, 1.0) * (w12.x * w0.y);
    sum += vec4(textureLod(TEX(g_Push.currentIndex), vec2(p0.x, p12.y), 0.0).xyz, 1.0) * (w0.x * w12.y);
    sum += vec4(textureLod(TEX(g_Push.currentIndex), vec2(p3.x, p12.y), 0.0).xyz, 1.0) * (w3.x * w12.y);
    sum += vec4(textureLod(TEX(g_Push.currentIndex), vec2(p12.x, p3.y), 0.0).xyz, 1.0) * (w12.x * w3.y);
    return clamp(sum.xyz / sum.w, 0.0, 1.0);
}

// Between, its detail this frame's alone where the two frames agree; where they do not (a light, smoke), their mean as before.
vec3 Steady(vec2 p, vec4 aim)
{
    vec2 v = 0.5 * aim.xy;
    float old = aim.z - 2.0 * floor(aim.z * 0.5);
    vec3 last = textureLod(TEX(g_Push.previousIndex), p + v, 0.0).xyz;
    if (old > 0.75)
        return last;
    vec3 now = Sharp(p - v);
    vec3 apart = abs(now - last);
    return mix(now, last, old * smoothstep(0.12, 0.35, max(apart.x, max(apart.y, apart.z))));
}

void main()
{
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec3 shown = texelFetch(TEX(g_Push.presentIndex), px, 0).xyz;
    vec3 plain = texelFetch(TEX(g_Push.currentIndex), px, 0).xyz;
    vec3 high = max(shown, plain), low = min(shown, plain);
    // (One step of 255 is not the interface: the resolve between the two may round.)
    vec3 apart = max(high - low - 1.5 / 255.0, vec3(0.0)) / max(high, vec3(0.04));
    float interface_ = clamp(max(apart.x, max(apart.y, apart.z)) * 10.0, 0.0, 1.0);
    if (interface_ == 1.0)
    {
        oColor = vec4(shown, 1.0);  // the interface alone
        return;
    }
    vec2 p = gl_FragCoord.xy * g_Push.pixel;
    vec4 aim = texelFetch(TEX(g_Push.aimIndex), px >> 1, 0);
    vec3 colour;
    if (aim.w < 0.5)
        colour = (g_Push.steady & 2u) != 0u && dot(abs(aim.xy), vec2(1.0)) > 0.0 ? Steady(p, aim) : Between(p, aim);
    else
    {
        vec2 at = gl_FragCoord.xy * 0.5 - 0.5, corner = floor(at), f = at - corner;
        // An outline: the four around, by their distance.
        ivec2 last = textureSize(TEX(g_Push.aimIndex), 0) - 1;
        colour = vec3(0.0);
        for (int i = 0; i < 4; ++i)
        {
            ivec2 o = ivec2(i & 1, i >> 1);
            vec2 w = mix(1.0 - f, f, vec2(o));
            colour += w.x * w.y * Between(p, texelFetch(TEX(g_Push.aimIndex), clamp(ivec2(corner) + o, ivec2(0), last), 0));
        }
    }
    if (g_Push.param1 != 0.0)
        colour = mix(colour, aim.z > 5.5 ? vec3(1.0, 0.0, 1.0) : aim.z > 3.5 ? vec3(0.0, 0.0, 1.0) : aim.z > 1.5 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), 0.5);
    oColor = vec4(mix(colour, shown, interface_), 1.0);
}
