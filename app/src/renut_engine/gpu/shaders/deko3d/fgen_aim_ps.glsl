#version 460
// fnxf_xiii-dk ubo=0x20 ssbo=0x2000 tex=1
// perf/exact-cpu (2026-12-31, fnxf_xiii_frame_generation 1): what the image between the last frame and this one is made of, at
// half the output's size, from the game's own motion (no optical flow). Each pixel looks for the surface that passes
// over it half way, which fgen_motion_ps.glsl wrote there. Written: its motion, how much of the last frame is read (the
// other hides it) and + 2 where one was found, and 1 on an outline, which
// fgen_mix_ps.glsl smooths.
// fgen_mix_ps.glsl reads the colours. Written for FNXF_XIII.
#extension GL_ARB_bindless_texture : require

layout(std140, binding = 5) uniform type_ConstantBuffer_UtilityPush
{
    uint motionIndex;       // this frame's half-size motion and distance
    uint motionPrevIndex;   // the last frame's
    uint halfAt;            // where this frame's half of g_Half begins; the top bit: clean outlines
    uint flowIndex;         // unused
    vec2 size;              // the output's size
    uint gather;            // 1: Beside reads its four distances at once
    uint lumaPrevIndex;     // unused
} g_Push;

layout(binding = 13, std430) readonly buffer Half { uint words[]; } g_Half;

layout(location = 0) out vec4 oAim;

#define TEX(i) sampler2D(uvec2(i, 0u))

vec4 MotionAt(uint index, vec2 uv, vec2 half_size)
{
    return texelFetch(TEX(index), clamp(ivec2(uv * half_size), ivec2(0), ivec2(half_size) - 1), 0);
}

// The current position whose surface is on 'p' half way, from a first motion: xy the position, z what is left (output
// pixels); 'm' its motion and distance.
vec3 Follow(vec2 p, vec2 seed, vec2 size, vec2 half_size, out vec4 m)
{
    vec4 first = MotionAt(g_Push.motionIndex, p - 0.5 * seed, half_size);
    vec2 c = p - 0.5 * first.xy;
    m = MotionAt(g_Push.motionIndex, c, half_size);
    vec2 left = (m.xy - first.xy) * size * 0.5;
    return vec3(p - 0.5 * m.xy, length(left));
}

uint HalfAt(ivec2 at, ivec2 kept)
{
    at = clamp(at, ivec2(0), kept - 1);
    return g_Half.words[int(g_Push.halfAt & 0x7FFFFFFFu) + at.y * kept.x + at.x];
}

// (Close: a cape a hand away from the back it hides is another surface. This frame alone is right too.)
bool SameSurface(float a, float b) { return abs(a - b) < 0.025 * max(a, b) + 0.01; }

// A nearer surface that moves otherwise beside 'at', where 'm' is seen: the way out of it (texture coordinates); 0 without one.
vec2 Beside(uint index, vec2 at, vec4 m, vec2 half_size)
{
    const vec2 kBeside[4] = vec2[4](vec2(-2.0, 0.0), vec2(2.0, 0.0), vec2(0.0, -2.0), vec2(0.0, 2.0));
    vec2 out_ = vec2(0.0);
    if (g_Push.gather != 0u)
    {
        // (The same texels' distances; their motion is read below only where one of them is nearer and another surface.)
        const ivec2 kOffsets[4] = ivec2[4](ivec2(-2, 0), ivec2(2, 0), ivec2(0, -2), ivec2(0, 2));
        vec4 z = textureGatherOffsets(TEX(index), (floor(at * half_size) + 1.0) / half_size, kOffsets, 2);
        if (!any(lessThan(z, m.zzzz)))
            return out_;
        bvec4 other = greaterThanEqual(abs(z - m.zzzz), 0.025 * max(z, m.zzzz) + 0.01);
        if (!any(bvec4(uvec4(other) & uvec4(lessThan(z, m.zzzz)))))
            return out_;
    }
    for (int i = 0; i < 4; ++i)
    {
        vec4 n = MotionAt(index, at + kBeside[i] / half_size, half_size);
        if (n.z < m.z && !SameSurface(n.z, m.z) && length((n.xy - m.xy) * g_Push.size) > 4.0)
            out_ -= kBeside[i];
    }
    return 1.5 * out_ / half_size;
}

void main()
{
    ivec2 kept = textureSize(TEX(g_Push.motionIndex), 0), px = ivec2(gl_FragCoord.xy);
    vec2 half_size = vec2(kept);
    vec2 p = gl_FragCoord.xy / half_size;
    // The surface fgen_motion_ps.glsl found here half way; a gap between its pixels takes a neighbour's.
    const uint kNone = 0xFFFFFFFFu, kNearer = 12u << 20;
    const ivec2 kAround[4] = ivec2[4](ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1));
    uint word = HalfAt(px, kept), nearest = kNone, farthest = 0u;
    int found = 0, nearer = 0;
    float edge = 0.0;
    ivec2 from = px, from_near = px, from_far = px;
    for (int i = 0; i < 4; ++i)
    {
        ivec2 at = clamp(px + kAround[i], ivec2(0), kept - 1);
        uint w = HalfAt(at, kept);
        // An outline: another surface that moves otherwise.
        // (One step apart is the rounding of one motion.)
        ivec2 turn = abs(ivec2(int((w >> 10) & 1023u) - int((word >> 10) & 1023u), int(w & 1023u) - int(word & 1023u)));
        if (turn.x + turn.y > 1 && max(w, word) - min(w, word) > kNearer)
            edge = 1.0;
        if (w == kNone)
            continue;
        ++found;
        if (word != kNone && w + kNearer < word)
            ++nearer;
        if (w < nearest) { nearest = w; from_near = at; }
        if (w >= farthest) { farthest = w; from_far = at; }
    }
    if (word == kNone && found >= 2) { word = farthest; from = from_far; }
    else if (nearer >= 3) { word = nearest; from = from_near; }
    vec4 m = vec4(0.0);
    bool good = word != kNone;
    if (good)
        m = texelFetch(TEX(g_Push.motionIndex), clamp(from - ivec2(int((word >> 10) & 1023u) - 512, int(word & 1023u) - 512), ivec2(0), kept - 1), 0);
    else
        good = Follow(p, vec2(0.0), g_Push.size, half_size, m).z < 1.5;
    // How much of the last frame: 1 where only it shows the surface, 0 where only this one does.
    float old = 1.0;
    if (good)
    {
        vec2 c = p - 0.5 * m.xy, q = p + 0.5 * m.xy;
        bool in_current = all(greaterThanEqual(c, vec2(0.0))) && all(lessThanEqual(c, vec2(1.0)));
        bool in_previous = all(greaterThanEqual(q, vec2(0.0))) && all(lessThanEqual(q, vec2(1.0)));
        // Another surface there in the last frame (it hid this one, or this one hid it): not read.
        float before = MotionAt(g_Push.motionPrevIndex, q, half_size).z;
        bool same = SameSurface(before, m.z);
        old = !in_previous ? 0.0 : !in_current ? 1.0 : same ? 0.5 : 0.0;
    }
    else
    {
        // No surface of this frame passes here half way: one that only the last frame still shows. Its motion is that of the
        // farthest surface around which the last frame had here, or the one it had then.
        const vec2 kFar[8] = vec2[8](vec2(-8.0, 0.0), vec2(8.0, 0.0), vec2(0.0, -8.0), vec2(0.0, 8.0),
                                     vec2(-18.0, -12.0), vec2(18.0, -12.0), vec2(-18.0, 12.0), vec2(18.0, 12.0));
        m = MotionAt(g_Push.motionPrevIndex, p, half_size);
        float farthest_ = -1.0;
        for (int i = 0; i < 8; ++i)
        {
            vec4 c = MotionAt(g_Push.motionIndex, p + kFar[i] / half_size, half_size);
            float then = MotionAt(g_Push.motionPrevIndex, p + 0.5 * c.xy, half_size).z;
            if (c.z > farthest_ && abs(then - c.z) < 0.08 * max(then, c.z) + 0.02)
            {
                farthest_ = c.z;
                m = c;
            }
        }
    }
    // The pixels beside a nearer surface hold some of its colour (strands of hair, a smoothed outline) and the motion of what is
    // behind: moved with it, they drew a thin line around a head as the camera turned. Read from the frame where nothing is beside;
    // where only one frame shows this, from a little further out.
    if ((g_Push.halfAt & 0x80000000u) != 0u)
    {
        vec2 now = Beside(g_Push.motionIndex, p - 0.5 * m.xy, m, half_size);
        vec2 then = Beside(g_Push.motionPrevIndex, p + 0.5 * m.xy, m, half_size);
        bool by_now = dot(abs(now), vec2(1.0)) > 0.0, by_then = dot(abs(then), vec2(1.0)) > 0.0;
        if (old == 0.5)
            old = by_now == by_then ? 0.5 : by_now ? 1.0 : 0.0;
        else if (old < 0.5)
            m.xy -= 2.0 * now;
        else
            m.xy += 2.0 * then;
    }
    float kind = good ? (m.w > 1.5 ? 3.0 : 1.0) : 0.0;
    oAim = vec4(m.xy, old + 2.0 * kind, edge);
}
