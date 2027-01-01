#!/usr/bin/env python3
"""perf/exact-cpu: builds audio_test.nro, the console test of app/src/cpu/fnxf_xiii_native_audio*.h.

The recompiled originals are taken from app/generated/default at build time (they are the game's: never committed) and
compiled with the flags the Switch build gives the generated files (read from its build.ninja), without LTO and PGO.
  python tools/native_audio_test/build.py [--build out/switch-o3-lto]
"""
import argparse, glob, os, re, subprocess
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser()
ap.add_argument('--build', default=os.path.join(ROOT, 'out', 'switch-o3-lto'))
a = ap.parse_args()
out = os.path.join(ROOT, 'out', 'audio_test')
os.makedirs(out, exist_ok=True)
NAMES = {'829C7260': '7260', '829C7310': '7310', '829C7178': '7178', '829C49D8': '49D8', '829BFF28': 'FF28', '829BFA90': 'FA90'}
body = ''
for path in glob.glob(os.path.join(ROOT, 'app', 'generated', 'default', '*_recomp.*.cpp')):
    text = open(path, encoding='utf-8').read()
    for addr, short in NAMES.items():
        m = re.search(r'^DEFINE_REX_FUNC\(sub_%s\) \{\n.*?^\}\n' % addr, text, re.S | re.M)
        if m:
            body += m.group(0).replace('DEFINE_REX_FUNC(sub_%s)' % addr, 'void Original%s(PPCContext& __restrict ctx, uint8_t* base)' % short)
assert body.count('void Original') == len(NAMES), 'an original is missing'
# the two constants of the resampler, in the harness's small window
for old, new in (('ctx.r8.s64 = -2112487424;', 'ctx.r8.s64 = int64_t(kPcmScale) - 1724;'), ('ctx.r10.s64 = -2113929216;', 'ctx.r10.s64 = int64_t(kOneAt) - 7204;')):
    assert body.count(old) == 1, old
    body = body.replace(old, new)
with open(os.path.join(out, 'original.cpp'), 'w', encoding='utf-8', newline='\n') as f:
    f.write('#include "fnxf_xiii_pch.h"\n#include "harness.h"\n' + body)
ninja = open(os.path.join(a.build, 'build.ninja'), encoding='utf-8').read()
m = re.search(r'^build \S*fnxf_xiii_recomp\.90\.cpp\.obj.*?\n\n', ninja, re.S | re.M).group(0)
def var(n):
    v = re.search(r'^  %s = (.*)$' % n, m, re.M)
    return v.group(1).replace('$:', ':').replace('$ ', ' ') if v else ''
flags = [f for f in (var('DEFINES') + ' ' + var('FLAGS') + ' ' + var('INCLUDES')).split()
         if not re.match(r'-flto|-fprofile|-fipa-pta|-Winvalid|-include|-ftest|--param|-fauto-profile', f) and not f.endswith(('cmake_pch.hxx', '.gch'))]
flags = [f.replace('\\"', '"') for f in flags]
D = os.environ.get('DEVKITPRO', 'C:/devkitPro')
B = D + '/devkitA64/bin/aarch64-none-elf-'
objs = []
procs = []
for src in (os.path.join(out, 'original.cpp'), os.path.join(HERE, 'native.cpp'), os.path.join(HERE, 'main.cpp')):
    o = os.path.join(out, os.path.basename(src) + '.o')
    objs.append(o)
    procs.append(subprocess.Popen([B + 'g++.exe'] + flags + ['-I' + HERE, '-I' + os.path.join(ROOT, 'app', 'generated', 'default'), '-I' + D + '/libnx/include',
                                  '-c', src, '-o', o], cwd=a.build))
assert not any([p.wait() for p in procs])
elf = os.path.join(out, 'audio_test.elf')
subprocess.run([B + 'g++.exe', '-specs=' + D + '/libnx/switch.specs', '-march=armv8-a+crc+crypto', '-mtune=cortex-a57', '-mtp=soft', '-fPIE', '-mearly-ra=none']
               + objs + ['-L' + D + '/libnx/lib', '-lnx', '-o', elf], check=True)
subprocess.run([D + '/tools/bin/elf2nro.exe', elf, os.path.join(out, 'audio_test.nro')], check=True)
print('made', os.path.join(out, 'audio_test.nro'))
