#version 460
// fnxf_xiii-dk ubo=0x4 ssbo=0x0 tex=1
// perf/exact-cpu (2026-12-31, fnxf_xiii_lanczos_table): lanczos2_ps.glsl for the 1024x576 picture on a 1280x720 target, its weights read from
// the table lanczos_table_ps.glsl made (texture index 1 of the shared constants) instead of six sines and ten divisions a
// pixel. The rest is that shader's, line for line.
//
// Credits:
//  - The shader: "lanczos2" by metallic77 (github.com/metallic77), libretro glsl-shaders, windowed/shaders/lanczos2.glsl
//    (github.com/libretro/glsl-shaders, pull request #294, 2023-09-12; the collection is distributed as GPL-3.0, the
//    file itself carries no licence header). Lanczos-2 with the 4x4 footprint read in 5 fetches: one bilinear fetch
//    for the middle 2x2 and four for the edges (the corners dropped).
//  - The kernel's cubic approximations (the 1.5672 / -2.6445 / ... coefficients, no sin per pixel): going-digital
//    (github.com/going-digital), the Chebyshev fit calculator at
//    gist.github.com/going-digital/752271db735a07da7617079482394543 (no licence stated there).
#extension GL_ARB_bindless_texture : require

layout(binding = 2, std140) uniform RenutUboShared { uvec4 v[85]; } g_UboShared;

layout(location = 0) in vec4 iTexCoord0;
layout(location = 0) out vec4 oC0;

void main()
{
    sampler2D src = sampler2D(uvec2(g_UboShared.v[0].x & 0xFFFFFu, 0u));
    const vec2 size = vec2(1024.0, 576.0);
    const vec2 inv = 1.0 / size;
    const vec2 last = (size - 0.5) * inv;

    // Source position in texels, and the texel centre below-left of it.
    const vec2 src_pos = iTexCoord0.xy * size;
    const vec2 src_centre = floor(src_pos - 0.5) + 0.5;
    // Per axis: x = the inner pair's weight (L(f) + L(1 - f)), y = the middle fetch's offset from the centre,
    // z = the outer tap before the pair (L(1 + f)), w = the one after it (L(2 - f)).
    sampler2D table = sampler2D(uvec2(g_UboShared.v[0].y & 0xFFFFFu, 0u));
    const vec4 px = texelFetch(table, ivec2(int(gl_FragCoord.x), 0), 0);
    const vec4 py = texelFetch(table, ivec2(int(gl_FragCoord.y), 1), 0);

    const vec2 w12 = vec2(px.x, py.x);
    vec4 wedge = vec4(px.z * w12.y, py.z * w12.x, px.w * w12.y, py.w * w12.x);

    const vec2 tc12 = min(inv * (src_centre + vec2(px.y, py.y)), last);
    const vec2 tc0 = min(inv * (src_centre - 1.0), last);
    const vec2 tc3 = min(inv * (src_centre + 2.0), last);

    const float sum = wedge.x + wedge.y + wedge.z + wedge.w + w12.x * w12.y;
    wedge /= sum;
    // fnxf_xiii (2026-11-08): the middle fetch's weight divided by the sum too (it was not: the total weight went
    // 1.000-1.026 with the pixel's phase, a faint grid repeating every 6 pixels at 1600x900 -> 1920x1080).
    const float centre = w12.x * w12.y / sum;

    oC0 = texture(src, vec2(tc12.x, tc0.y)) * wedge.y +
          texture(src, vec2(tc0.x, tc12.y)) * wedge.x +
          texture(src, tc12) * centre +
          texture(src, vec2(tc3.x, tc12.y)) * wedge.z +
          texture(src, vec2(tc12.x, tc3.y)) * wedge.w;
}
