#version 460
// fnxf_xiii-dk ubo=0x20 ssbo=0x0 tex=0
// perf/exact-cpu (2026-12-31, fnxf_xiii_lanczos_table): what lanczos2_ps.glsl computes in every pixel from its column alone (row 0) and from
// its row alone (row 1), by the same arithmetic, once, into a 1280x2 texture. For 1024x576 to 1280x720 only.
//
// Credits:
//  - The shader: "lanczos2" by metallic77 (github.com/metallic77), libretro glsl-shaders, windowed/shaders/lanczos2.glsl
//    (github.com/libretro/glsl-shaders, pull request #294, 2023-09-12; the collection is distributed as GPL-3.0, the
//    file itself carries no licence header). Lanczos-2 with the 4x4 footprint read in 5 fetches: one bilinear fetch
//    for the middle 2x2 and four for the edges (the corners dropped).
//  - The kernel's cubic approximations (the 1.5672 / -2.6445 / ... coefficients, no sin per pixel): going-digital
//    (github.com/going-digital), the Chebyshev fit calculator at
//    gist.github.com/going-digital/752271db735a07da7617079482394543 (no licence stated there).

layout(std140, binding = 5) uniform type_ConstantBuffer_UtilityPush
{
    vec2 scale;
    vec2 translate;
    uint textureIndex;
    uint samplerIndex;
    float param0;
    float param1;
} g_Push;

layout(location = 0) out vec4 oC0;

vec4 LanczosAxis(float f)
{
    const float PI = 3.14159265;
    f = max(f, 1e-4);
    const float k = 2.0 * sin(PI * f) / (PI * PI);
    const float h = sin(0.5 * PI * f), c = cos(0.5 * PI * f);
    const float g = 1.0 - f, u = 1.0 + f, v = 2.0 - f;
    const float a = k * h / (f * f), b = k * c / (g * g);
    return vec4(a + b, b / (a + b), -k * c / (u * u), -k * h / (v * v));
}

void main()
{
    const bool row = gl_FragCoord.y > 1.0;
    // The picture's coordinate at this pixel's centre, as the draw's texture coordinate has it, then lanczos2_ps.glsl's lines.
    const float coord = row ? gl_FragCoord.x / 720.0 : gl_FragCoord.x / 1280.0;
    const float src_pos = coord * (row ? 576.0 : 1024.0);
    const float src_centre = floor(src_pos - 0.5) + 0.5;
    oC0 = LanczosAxis(src_pos - src_centre);
}
