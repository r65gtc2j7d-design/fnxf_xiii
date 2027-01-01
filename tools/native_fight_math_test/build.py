#!/usr/bin/env python3
"""perf/exact-cpu: builds the comparison of app/src/cpu/fnxf_xiii_native_fight_math.h and
fnxf_xiii_native_scene_loops.h with the recompiled originals.

  python tools/native_fight_math_test/build.py             out/fight_math_test/fight_math_test.exe [SEED [SCALE [CASE]]]
  python tools/native_fight_math_test/build.py --switch    out/fight_math_test/fight_math_test.nro (writes
                                                           sdmc:/switch/fight_math_test.txt; + leaves)
The originals and everything they call are taken from app/generated/default at build time (they are the game's: never
committed). PC: clang -O0, so that no arithmetic moves across a change of the flush mode. Switch: the game build's flags.
"""
import glob, os, re, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
GEN = os.path.join(ROOT, 'app', 'generated', 'default')
OUT = os.path.join(ROOT, 'out', 'fight_math_test')
SWITCH = '--switch' in sys.argv
os.makedirs(OUT, exist_ok=True)

FUNC = re.compile(r'^(?:DEFINE_REX_FUNC\((?P<a>sub_\w+)\)|extern "C" [^\n;]*?(?P<b>__fast_sub_\w+)\([^\n;]*\)) \{\n.*?^\}\n', re.S | re.M)
found = {}
for path in glob.glob(os.path.join(GEN, '*_recomp.*.cpp')):
    for m in FUNC.finditer(open(path, encoding='utf-8').read()):
        found[m.group('a') or m.group('b')] = m.group(0)
todo, need = ['sub_8292BA60', 'sub_82296108', 'sub_82295E28', 'sub_828B3F90', 'sub_827A79F0', 'sub_827E0E80', 'sub_827E0958',
              'sub_8280E9B0', 'sub_823DC388', 'sub_826C3E50'], []
# main.cpp has its own: a memset, a draw that notes its arguments, room in the command buffer
STUBS = ['sub_82984A88', 'sub_827E0C88', '__fast_sub_826CB8F8']
while todo:
    n = todo.pop()
    if n in need:
        continue
    need.append(n)
    todo += [c for c in re.findall(r'(__fast_sub_[0-9A-F]{8}|sub_[0-9A-F]{8})\(ctx, base', found[n]) if c not in STUBS]
body = ''.join(found[n].split(' {\n', 1)[0] + ';\n' if n.startswith('__fast') else 'REX_EXTERN(__imp__%s);\n' % n for n in STUBS)
for n in need:
    if n.startswith('__fast'):
        body += found[n].split(' {\n', 1)[0] + ';\n'
    else:
        body += 'REX_EXTERN(__imp__%s); REX_EXTERN(%s);\n' % (n, n)
body += '\n'.join(found[n] for n in need)
with open(os.path.join(OUT, 'original.cpp'), 'w', encoding='utf-8', newline='\n') as f:
    f.write('#include "fnxf_xiii_pch.h"\n#define ppc_trap(ctx, base, t) __builtin_trap()  // no log here\n' + body)
print(len(need), 'functions of the game')
SRC = [os.path.join(OUT, 'original.cpp'), os.path.join(HERE, 'main.cpp'), os.path.join(ROOT, 'sdk', 'src', 'core', 'ppc_estimates.cpp')]


def compile_all(cxx, flags, cwd, ext):
    objs = [os.path.join(OUT, os.path.basename(s) + ext) for s in SRC]
    procs = [subprocess.Popen([cxx] + flags + ['-c', s, '-o', o], cwd=cwd) for s, o in zip(SRC, objs)]
    if any([p.wait() for p in procs]):
        sys.exit('compile failed')
    return objs


if not SWITCH:
    R = ROOT + '/sdk'
    cxx = 'C:/Program Files/LLVM/bin/clang++.exe'
    flags = ['-O0', '-std=c++23', '-march=x86-64-v3', '-DNOMINMAX', '-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH', '-D_CRT_SECURE_NO_WARNINGS',
             '-w', '-ffp-contract=off', f'-I{R}/include', f'-I{ROOT}/out/host/include', f'-I{R}/thirdparty/fmt/include',
             f'-I{R}/thirdparty/simde', f'-I{R}/thirdparty/simde/simde', f'-I{R}/thirdparty/spdlog/include',
             f'-isystem{R}/thirdparty/tomlplusplus/include', f'-I{GEN}', f'-I{HERE}']
    exe = os.path.join(OUT, 'fight_math_test.exe')
    subprocess.run([cxx] + compile_all(cxx, flags, ROOT, '.obj') + ['-o', exe], check=True)
    print('made', exe)
    sys.exit()

build = os.path.join(ROOT, 'out', 'switch-o3-lto')
D = os.environ.setdefault('DEVKITPRO', 'C:/devkitPro')
B = D + '/devkitA64/bin/aarch64-none-elf-'
m = re.search(r'^build \S*fnxf_xiii_recomp\.90\.cpp\.obj.*?\n\n', open(os.path.join(build, 'build.ninja'), encoding='utf-8').read(), re.S | re.M).group(0)


def var(n):
    v = re.search(r'^  %s = (.*)$' % n, m, re.M)
    return v.group(1).replace('$:', ':').replace('$ ', ' ') if v else ''


flags = [f.replace('\\"', '"') for f in (var('DEFINES') + ' ' + var('FLAGS') + ' ' + var('INCLUDES')).split()
         if not re.match(r'-flto|-fprofile|-fipa-pta|-Winvalid|-include|-ftest|--param|-fauto-profile', f) and not f.endswith(('cmake_pch.hxx', '.gch'))]
flags += ['-DREX_STORE_CARDS_OFF', '-I' + HERE, '-I' + GEN, '-I' + D + '/libnx/include']
objs = compile_all(B + 'g++.exe', flags, build, '.o')
elf = os.path.join(OUT, 'fight_math_test.elf')
subprocess.run([B + 'g++.exe', '-specs=' + D + '/libnx/switch.specs', '-march=armv8-a+crc+crypto', '-mtune=cortex-a57', '-mtp=soft', '-fPIE', '-mearly-ra=none']
               + objs + ['-L' + D + '/libnx/lib', '-lnx', '-o', elf], check=True)
subprocess.run([D + '/tools/bin/elf2nro.exe', elf, elf[:-3] + 'nro'], check=True)
print('made', elf[:-3] + 'nro')
