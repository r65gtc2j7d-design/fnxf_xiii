#!/usr/bin/env python3
"""perf/exact-cpu: builds out/ms_test/ms_test.nro (tools/test_ms_compression.cpp) with its shaders."""
import os, subprocess
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = os.environ.get('DEVKITPRO', 'C:/devkitPro')
os.environ.setdefault('DEVKITPRO', D)
out = os.path.join(ROOT, 'out', 'ms_test')
os.makedirs(out, exist_ok=True)
UAM = os.path.join(ROOT, 'out', 'host-uam', 'uam.exe')
SHADERS = {
    'kScene': ('vert', """#version 460
layout(location = 0) out vec4 colour;
uint h(uint v) { v = v * 747796405u + 2891336453u; v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u; return (v >> 22u) ^ v; }
float r(uint n) { return float(h(n) >> 8u) / 16777216.0; }
void main() {
    uint t = uint(gl_VertexID) / 3u, v = uint(gl_VertexID);
    float size = r(t * 7u + 1u); size = 0.02 + size * size * 0.8;
    vec2 centre = vec2(r(t * 7u + 2u), r(t * 7u + 3u)) * 2.2 - 1.1;
    gl_Position = vec4(centre + (vec2(r(v * 11u + 5u), r(v * 11u + 6u)) - 0.5) * 2.0 * size, r(t * 7u + 4u) * 0.9 + r(v * 11u + 7u) * 0.1, 1.0);
    colour = vec4(r(v * 11u + 8u), r(v * 11u + 9u), r(v * 11u + 10u), 0.2 + 0.7 * r(t * 7u + 5u));
    if ((t & 3u) == 0u) colour = vec4(r(t), r(t + 1000u), r(t + 2000u), 0.5);
}
"""),
    'kPaint': ('frag', """#version 460
layout(location = 0) in vec4 colour;
layout(location = 0) out vec4 painted;
void main() { painted = colour; }
"""),
    'kQuad': ('vert', """#version 460
void main() { gl_Position = vec4(vec2((gl_VertexID << 1) & 2, gl_VertexID & 2) * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0); }
"""),
    'kFetch': ('frag', """#version 460
layout(binding = 0) uniform sampler2D src;
layout(location = 0) out vec4 fetched;
void main() { fetched = texelFetch(src, ivec2(gl_FragCoord.xy), 0); }
"""),
    'kFetchStencil': ('frag', """#version 460
layout(binding = 0) uniform usampler2D src;
layout(location = 0) out uint fetched;
void main() { fetched = texelFetch(src, ivec2(gl_FragCoord.xy), 0).x; }
""")}
h = ''
for name, (stage, text) in SHADERS.items():
    src, dst = (os.path.join(out, name + x) for x in ('.glsl', '.dksh'))
    open(src, 'w', newline='\n').write(text)
    subprocess.run([UAM, '-s', stage, '-o', dst, src], check=True)
    h += f'alignas(256) static const unsigned char {name}[] = {{' + ','.join(str(b) for b in open(dst, 'rb').read()) + '};\n'
open(os.path.join(out, 'ms_shaders.h'), 'w', newline='\n').write(h)
elf, nro = (os.path.join(out, 'ms_test.' + x) for x in ('elf', 'nro'))
subprocess.run([D + '/devkitA64/bin/aarch64-none-elf-g++.exe', '-O2', '-std=c++20', '-D__SWITCH__', '-march=armv8-a+crc+crypto',
                '-mtune=cortex-a57', '-mtp=soft', '-fPIE', '-specs=' + D + '/libnx/switch.specs', '-I' + D + '/libnx/include',
                '-I' + out, os.path.join(ROOT, 'tools', 'test_ms_compression.cpp'), '-L' + D + '/libnx/lib', '-ldeko3dd', '-lnx',
                '-o', elf], check=True)
subprocess.run([D + '/tools/bin/elf2nro.exe', elf, nro], check=True)
print('made', nro)
