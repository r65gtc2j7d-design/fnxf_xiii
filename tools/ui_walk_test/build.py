#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): fnxf_xiii_native_ui_walk against the loop it replaces, on the PC.

  python tools/ui_walk_test/build.py      makes and runs out/ui_walk_test/ui_walk_test.exe [SEED [MOVIES]]
sub_82585A68 and sub_82584E08 are taken from app/generated/default at build time, tools/ui_walk.py run on a copy (they are
the game's: never committed); the functions that make the objects are stand-ins that note their arguments.
"""
import glob, os, re, shutil, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
GEN = os.path.join(ROOT, 'app', 'generated', 'default')
OUT = os.path.join(ROOT, 'out', 'ui_walk_test')
COPY = os.path.join(OUT, 'gen')
shutil.rmtree(COPY, ignore_errors=True)
os.makedirs(COPY)
WANT = ['sub_82585A68', '__fast_sub_82585A68', 'sub_82584E08', '__fast_sub_82584E08', 'sub_822058B8', '__fast_sub_822058B8']
FUNC = re.compile(r'^(?:DEFINE_REX_FUNC\((?P<a>sub_\w+)\)|extern "C" [^\n;]*?(?P<b>__fast_sub_\w+)\([^\n;]*\)) \{\n.*?^\}\n', re.S | re.M)
for path in glob.glob(os.path.join(GEN, '*_recomp.*.cpp')):
    text = open(path, encoding='utf-8').read()
    if any('__fast_%s(PPCContext' % n in text for n in ('sub_82585A68', 'sub_82584E08', 'sub_822058B8', 'sub_82585F18')):
        shutil.copy(path, COPY)
subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'ui_walk.py'), '--gen', COPY], check=True)
found = {}
for path in glob.glob(os.path.join(COPY, '*.cpp')):
    for m in FUNC.finditer(open(path, encoding='utf-8').read()):
        found[m.group('a') or m.group('b')] = m.group(0)
source = '\n'.join(found[n] for n in WANT)
protos = dict(re.findall(r'^(extern "C" \w+ __fast_(sub_\w+)\([^\n;]*\));', ''.join(open(p, encoding='utf-8').read() for p in glob.glob(
    os.path.join(GEN, '*_funcs.*.h'))), re.M) and [(n, p) for p, n in re.findall(r'^(extern "C" \w+ __fast_(sub_\w+)\([^\n;]*\));', ''.join(
        open(p, encoding='utf-8').read() for p in glob.glob(os.path.join(GEN, '*_funcs.*.h'))), re.M)])
used = sorted(set(re.findall(r'__fast_(sub_[0-9A-F]{8})\(ctx, base', source)) - {n for n in WANT})
text = '#include "fnxf_xiii_pch.h"\n#define ppc_trap(ctx, base, t) __builtin_trap()\nuint64_t Made(PPCContext &ctx, uint32_t who, std::initializer_list<uint64_t> args);\n'
for n in used:
    args = ', '.join(re.findall(r'\bp_\w+', protos[n]))
    text += '%s { %sMade(ctx, 0x%s, {%s}); }\n' % (protos[n], 'return ' if ' uint64_t __fast' in protos[n] else '', n[4:], args)
text += ''.join(protos[n[7:]] + ';\n' for n in WANT if n.startswith('__fast'))
for n in WANT:
    if not n.startswith('__fast'):
        text += 'REX_EXTERN(__imp__%s); REX_EXTERN(%s);\n' % (n, n)
with open(os.path.join(OUT, 'original.cpp'), 'w', encoding='utf-8', newline='\n') as f:
    f.write(text + source)
print(len(used), 'stand-ins')
R = ROOT + '/sdk'
flags = ['-O1', '-std=c++23', '-march=x86-64-v3', '-DNOMINMAX', '-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH', '-D_CRT_SECURE_NO_WARNINGS',
         '-w', '-ffp-contract=off', f'-I{R}/include', f'-I{ROOT}/out/host/include', f'-I{R}/thirdparty/fmt/include',
         f'-I{R}/thirdparty/simde', f'-I{R}/thirdparty/simde/simde', f'-I{R}/thirdparty/spdlog/include',
         f'-isystem{R}/thirdparty/tomlplusplus/include', f'-I{GEN}', f'-I{ROOT}/app/src/cpu']
SRC = [os.path.join(OUT, 'original.cpp'), os.path.join(HERE, 'main.cpp'), os.path.join(ROOT, 'app', 'src', 'cpu', 'fnxf_xiii_ui_walk.cpp'),
       os.path.join(ROOT, 'sdk', 'src', 'core', 'ppc_estimates.cpp')]
objs = [os.path.join(OUT, os.path.basename(s) + '.obj') for s in SRC]
cxx = 'C:/Program Files/LLVM/bin/clang++.exe'
if any([p.wait() for p in [subprocess.Popen([cxx] + ([f'-I{HERE}/shim'] if 'fnxf_xiii_ui_walk' in s else []) + flags + ['-c', s, '-o', o]) for s, o in zip(SRC, objs)]]):
    sys.exit('compile failed')
exe = os.path.join(OUT, 'ui_walk_test.exe')
subprocess.run([cxx] + objs + ['-o', exe], check=True)
sys.exit(subprocess.run([exe] + sys.argv[1:]).returncode)
