#!/usr/bin/env python3
"""perf/exact-cpu: builds out/resolve_test/resolve_test.nro (tools/test_msaa_resolve.cpp) with its candidate shaders."""
import os, subprocess
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = os.environ.get('DEVKITPRO', 'C:/devkitPro')
os.environ.setdefault('DEVKITPRO', D)
out = os.path.join(ROOT, 'out', 'resolve_test')
os.makedirs(out, exist_ok=True)
UAM = os.path.join(ROOT, 'out', 'host-uam', 'uam.exe')
VS = '''#version 460
layout(location = 0) out vec2 uv;
void main() { uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); gl_Position = vec4(uv * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0); }
'''
HEAD = '''#version 460
layout(binding = 0) uniform sampler2D src;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 colour;
'''
TWO = 'ivec2 p = ivec2(gl_FragCoord.xy); vec4 v = (texelFetch(src, ivec2(p.x * 2, p.y), 0) + texelFetch(src, ivec2(p.x * 2 + 1, p.y), 0)) * 0.5;'
ONE = 'vec4 v = textureLod(src, gl_FragCoord.xy / vec2(textureSize(src, 0) >> ivec2(1, 0)), 0.0);'
UV = 'vec4 v = textureLod(src, uv, 0.0);'
FS = {'two': TWO, 'two_up': TWO + ' v += 0.125 / 255.0;', 'two_down': TWO + ' v -= 0.125 / 255.0;',
      'linear': ONE, 'linear_up': ONE + ' v += 0.125 / 255.0;', 'linear_down': ONE + ' v -= 0.125 / 255.0;',
      'uv_up': UV + ' v += 0.125 / 255.0;', 'uv_down': UV + ' v -= 0.125 / 255.0;'}
def shader(name, stage, text):
    src, dst = (os.path.join(out, name + x) for x in ('.glsl', '.dksh'))
    open(src, 'w', newline='\n').write(text)
    subprocess.run([UAM, '-s', stage, '-o', dst, src], check=True)
    return ','.join(str(b) for b in open(dst, 'rb').read())
h = 'alignas(256) static const unsigned char kVs[] = {' + shader('vs', 'vert', VS) + '};\n'
for n, body in FS.items():
    h += f'alignas(256) static const unsigned char k_{n}[] = {{' + shader(n, 'frag', HEAD + 'void main() { ' + body + ' colour = v; }\n') + '};\n'
AT = 'texelFetch(src, ivec2(int(gl_FragCoord.x) * 2 + %d, int(gl_FragCoord.y)), 0)'
PAIR = {'sample0': HEAD + 'void main() { colour = ' + AT % 0 + '; }\n', 'sample1': HEAD + 'void main() { colour = ' + AT % 1 + '; }\n',
        'samples': HEAD + 'layout(location = 1) out vec4 second;\nvoid main() { colour = ' + AT % 0 + '; second = ' + AT % 1 + '; }\n'}
for n, text in PAIR.items():
    h += f'alignas(256) static const unsigned char k_{n}[] = {{' + shader(n, 'frag', text) + '};\n'
h += 'struct Candidate { const char *name; const unsigned char *data; uint32_t size; };\nstatic const Candidate kCandidates[] = {'
h += ', '.join(f'{{"{n}", k_{n}, sizeof(k_{n})}}' for n in FS) + '};\n' + f'static constexpr int kCandidateCount = {len(FS)};\n'
open(os.path.join(out, 'resolve_shaders.h'), 'w', newline='\n').write(h)
elf, nro = (os.path.join(out, 'resolve_test.' + x) for x in ('elf', 'nro'))
subprocess.run([D + '/devkitA64/bin/aarch64-none-elf-g++.exe', '-O2', '-std=c++20', '-D__SWITCH__', '-march=armv8-a+crc+crypto',
                '-mtune=cortex-a57', '-mtp=soft', '-fPIE', '-specs=' + D + '/libnx/switch.specs', '-I' + D + '/libnx/include',
                '-I' + out, os.path.join(ROOT, 'tools', 'test_msaa_resolve.cpp'), '-L' + D + '/libnx/lib', '-ldeko3dd', '-lnx',
                '-o', elf], check=True)
subprocess.run([D + '/tools/bin/elf2nro.exe', elf, nro], check=True)
print('made', nro)
