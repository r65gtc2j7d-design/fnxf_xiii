#version 460
// fnxf_xiii-dk ubo=0x30 ssbo=0x2000 tex=1
// perf/exact-cpu (2026-12-31, fnxf_xiii_frame_generation): the scene's motion at half the output's size, for the generated
// image (render/fgen.cpp): of the surfaces around a pixel, the nearest one's motion (previous minus current position, in
// texture coordinates) and its distance. Each pixel is also written where its surface is half way between the two frames (the nearest one
// wins: a minimum of distance and offset in one word, as FSR 3's reprojected motion field), for fgen_aim_ps.glsl. Written for FNXF_XIII; the nearest-depth dilation is the one FSR 3 describes.
#extension GL_ARB_bindless_texture : require

layout(std140, binding = 5) uniform type_ConstantBuffer_UtilityPush
{
    vec2 scale;         // the scene's size as drawn
    vec2 translate;     // the projection's A and B
    uint textureIndex;  // the motion target
    uint samplerIndex;  // the depth target
    float param0;       // samples a pixel (1, 2, 4, 8), + 16 to write the second half of g_Half and empty the first, + 32 where
                        // the depth has one, + 64, 128, 256 the profile's test (render/fgen.cpp)
    float param1;       // the output's width over 2
} g_Push;

// What stood still between the two frames: its last clip position is its present one (a row) times this.
layout(std140, binding = 4) uniform Camera
{
    vec4 row0, row1, row2, row3;
    vec4 on;            // x: 1 where it was found
} g_Camera;

layout(binding = 13, std430) buffer Half { uint words[]; } g_Half;

layout(location = 0) out vec4 oMotion;

void main()
{
    sampler2D motion = sampler2D(uvec2(g_Push.textureIndex, 0u));
    sampler2D depth = sampler2D(uvec2(g_Push.samplerIndex, 0u));
    ivec2 size = ivec2(g_Push.scale);
    int bits = int(g_Push.param0 + 0.5), samples = bits & 15;
    bool second = (bits & 16) != 0;
    ivec2 grid = ivec2(samples >= 8 ? 4 : samples >= 2 ? 2 : 1, samples >= 4 ? 2 : 1);
    ivec2 depth_grid = (bits & 32) != 0 ? ivec2(1) : grid;
    vec2 at = gl_FragCoord.xy * g_Push.scale / vec2(g_Push.param1, g_Push.param1 * 0.5625);
    ivec2 centre = ivec2(at);
    float best = 2.0;
    ivec2 where = centre;
    for (int i = 0; i < 5; ++i)
    {
        if (i != 0 && (bits & 128) != 0)
            break;
        ivec2 o = i == 0 ? ivec2(0) : ivec2((i & 1) * 2 - 1, (i > 2) ? 1 : -1);
        ivec2 p = clamp(centre + o, ivec2(0), size - 1);
        float d = texelFetch(depth, p * depth_grid, 0).x;
        if (d < best)
        {
            best = d;
            where = p;
        }
    }
    vec2 m = vec2(0.0);
    if ((bits & 64) == 0)
        m = texelFetch(motion, where * grid, 0).xy * vec2(0.5, -0.5);
    // (Zero is written over a still draw's by blending: a colour that is not a number would stay one.)
    if (!(abs(m.x) + abs(m.y) < 1e6))
        m = vec2(0.0);
    // No draw wrote a motion here (the sky), or one the last frame did not have (it has just come into view: written as none at
    // all, exactly): it moves with the camera. Left as still, it was drawn twice, a camera's step apart, every other image.
    float kind = 1.0;
    if (g_Camera.on.x != 0.0 && m.x == 0.0 && m.y == 0.0)
    {
        vec2 uv = (vec2(where) + 0.5) / g_Push.scale;
        vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        vec4 then = ndc.x * g_Camera.row0 + ndc.y * g_Camera.row1 + best * g_Camera.row2 + g_Camera.row3;
        if (then.w > 1e-6)
        {
            m = clamp((then.xy / then.w - ndc) * vec2(0.5, -0.5), vec2(-1.0), vec2(1.0));
            kind = 2.0;
        }
    }
    // z_ndc = -A - B / z: the distance -z = B / (z_ndc + A).
    float denominator = best + g_Push.translate.x;
    float distance_ = abs(denominator) > 1e-9 ? g_Push.translate.y / denominator : 60000.0;
    distance_ = clamp(distance_, 0.0, 60000.0);
    oMotion = vec4(m, distance_, kind);
    if ((bits & 256) != 0)
        return;
    ivec2 kept = ivec2(ceil(vec2(g_Push.param1, g_Push.param1 * 0.5625)));
    int words = kept.x * kept.y;
    ivec2 px = ivec2(gl_FragCoord.xy);
    // The half the next frame writes, emptied.
    g_Half.words[px.y * kept.x + px.x + (second ? 0 : words)] = 0xFFFFFFFFu;
    ivec2 to = ivec2(floor(gl_FragCoord.xy + 0.5 * m * vec2(kept))), o = to - px;
    if (all(greaterThanEqual(to, ivec2(0))) && all(lessThan(to, kept)) && all(lessThan(abs(o), ivec2(512))))
    {
        uint near = uint(clamp((log2(max(distance_, 0.03125)) + 5.0) * 195.0, 0.0, 4094.0));
        atomicMin(g_Half.words[to.y * kept.x + to.x + (second ? words : 0)],
                  near << 20 | uint(o.x + 512) << 10 | uint(o.y + 512));
    }
}
