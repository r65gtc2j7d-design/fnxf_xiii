"""Builds the two sides of args_difftest on the PC (Windows, clang) and its runner.

  python build.py OUT off=DIR[,-DFLAG...] on=DIR[,-DFLAG...] [-j 6]

DIR is a generated tree (rexglue codegen, before or after tools/post_codegen_switch.py). Its fnxf_xiii_pch.h must end
with `#ifdef DT_ENV / #include ".../dt.h" / #endif` (added here when missing: use a copy, not app/generated).
Then, in OUT:  run.exe PART PARTS TRIALS [LIMIT]
"""
import concurrent.futures, pathlib, re, subprocess, sys, os, zlib
HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent.parent
R = REPO / 'sdk'
CXX = 'C:/Program Files/LLVM/bin/clang++.exe'
FLAGS = ['-O0', '-std=c++23', '-march=x86-64-v3', '-DDT_ENV', '-DNOMINMAX', '-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH',
         '-D_CRT_SECURE_NO_WARNINGS', '-DREX_VMX_EST_TABLES', '-w', '-ffp-contract=off', f'-I{R}/include', f'-I{REPO}/out/host/include',
         f'-I{R}/thirdparty/fmt/include', f'-I{R}/thirdparty/simde', f'-I{R}/thirdparty/simde/simde',
         f'-I{R}/thirdparty/spdlog/include', f'-isystem{R}/thirdparty/tomlplusplus/include']

# app functions that are not called as the game's are (tools/ui_walk.py): nothing kept, so the loop runs
OWN = {'FnxfXiiiUiWalkForget': 'extern "C" void FnxfXiiiUiWalkForget() {}',
       'FnxfXiiiUiWalk': 'extern "C" uint64_t FnxfXiiiUiWalk(PPCContext& __restrict, uint8_t*, uint32_t, uint32_t, uint64_t, uint64_t (*)(PPCContext& __restrict, uint8_t*, uint64_t, uint64_t, uint64_t)) { return 0; }',
       # tools/contact_queries.py, tools/effect_take.py: the game's own code runs
       'FnxfXiiiContactQuery': 'extern "C" uint32_t FnxfXiiiContactQuery(PPCContext& __restrict, uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, void (*)(PPCContext& __restrict, uint8_t*), uint64_t (*)(PPCContext& __restrict, uint8_t*, uint64_t, uint64_t, uint64_t), void (*)(PPCContext& __restrict, uint8_t*), uint64_t (*)(PPCContext& __restrict, uint8_t*, uint64_t, uint64_t)) { return 0; }',
       'FnxfXiiiContactQueryEnd': 'extern "C" void FnxfXiiiContactQueryEnd(uint8_t*, uint32_t) {}',
       'FnxfXiiiEffectTake': 'extern "C" uint64_t FnxfXiiiEffectTake(PPCContext& __restrict, uint8_t*, uint32_t) { return ~uint64_t(0); }',
       'FnxfXiiiEffectBegin': 'extern "C" void FnxfXiiiEffectBegin(PPCContext& __restrict, uint8_t*, uint32_t, uint32_t) {}',
       # tools/stack_pointer.py (-DREX_STACK_POINTER_CHECK): a proof that does not hold here
       'FnxfXiiiStackPointerLost': 'extern "C" void FnxfXiiiStackPointerLost(const char*, uint64_t, uint64_t) { ::dt::Mix(0, 0xBAD2); }'}
# system functions that never come back: the trial stops there (the game's code after such a call is not the function's)
OWN.update({'__imp__' + n: f'extern "C" void __imp__{n}(PPCContext& __restrict, uint8_t*) {{ ::dt::Abort(); }}'
            for n in ('KeBugCheck', 'KeBugCheckEx', 'RtlRaiseException', 'ExTerminateThread', 'HalReturnToFirmware', 'XamLoaderTerminateTitle')})


def run(cmd, **k):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, errors='replace', creationflags=0x4000, **k)
    return r.returncode, r.stdout + r.stderr


def main():
    out = pathlib.Path(sys.argv[1]).resolve()
    out.mkdir(parents=True, exist_ok=True)
    jobs = int(sys.argv[sys.argv.index('-j') + 1]) if '-j' in sys.argv else 6
    for arg in sys.argv[2:]:
        if '=' not in arg:
            continue
        name, d = arg.split('=', 1)
        d, *flags = d.split(',')
        d = pathlib.Path(d).resolve()
        flags = FLAGS + flags
        o = out / name
        o.mkdir(exist_ok=True)
        pch = d / 'fnxf_xiii_pch.h'
        text = pch.read_text(encoding='utf8')
        if 'DT_ENV' not in text:
            pch.write_text(text + f'\n#ifdef DT_ENV\n#include "{(HERE / "dt.h").as_posix()}"\n#endif\n', encoding='utf8')
        inc = f'-I{d}'
        c, t = run([CXX, *flags, inc, '-x', 'c++-header', pch, '-o', o / 'pch.pch'])
        if c:
            sys.exit(t[:3000])
        src = sorted(d.glob('fnxf_xiii_recomp.*.cpp')) + [d / 'fnxf_xiii_init.cpp', HERE / 'side.cpp']

        def one(s):
            obj = o / (s.stem + '.obj')
            if obj.exists() and obj.stat().st_mtime > max(s.stat().st_mtime, (HERE / 'dt.h').stat().st_mtime):
                return obj, 0, ''
            c, t = run([CXX, *flags, inc, '-include-pch', o / 'pch.pch', '-c', s, '-o', obj])
            return obj, c, t
        with concurrent.futures.ThreadPoolExecutor(jobs) as p:
            res = list(p.map(one, src))
        bad = [(x[0].name, x[2][:600]) for x in res if x[1]]
        print(name, len(res), 'files,', len(bad), 'failed', *bad[:4], sep='\n')
        if bad:
            sys.exit(1)
        objs = [x[0] for x in res]
        rsp = o / 'link.rsp'
        dll = out / f'dt_{name}.dll'

        def link(extra):
            rsp.write_text('\n'.join(f'"{x.as_posix()}"' for x in objs + extra), encoding='utf8')
            return run([CXX, '-shared', '-fuse-ld=lld', f'@{rsp}', '-o', dll, '-Wl,/errorlimit:0', '-Wl,/OPT:NOREF', '-Wl,/OPT:NOICF'])
        c, t = link([])
        # lld prints __imp__X (the recompiled code's name of an import) as a dllimport of _X
        miss = sorted({('__imp_' + n if imp else n) for imp, n in re.findall(r'undefined symbol: (__declspec\(dllimport\) )?(\S+)', t)})
        if miss:  # imports and the functions the app writes itself: they leave the recompiled code
            code = ['#include "fnxf_xiii_pch.h"']
            for m in miss:  # (numbered by their names: two trees that do not hook the same functions compare too)
                code.append(OWN.get(m) or f'extern "C" void {m}(PPCContext& __restrict ctx, uint8_t* base) {{ ::dt::Leave(ctx, {0x10000 + (zlib.crc32(m.encode()) & 0xFFFFFF)}); }}')
            (o / 'stubs.cpp').write_text('\n'.join(code), encoding='utf8')
            c, t = run([CXX, *flags, inc, '-include-pch', o / 'pch.pch', '-c', o / 'stubs.cpp', '-o', o / 'stubs.obj'])
            if not c:
                c, t = link([o / 'stubs.obj'])
        print(name, 'link', c, len(miss), 'outside functions', t[:1500] if c else '')
        (out / f'{name}_outside.txt').write_text('\n'.join(miss))
    c, t = run([CXX, '-O2', '-std=c++20', '-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH', HERE / 'run.cpp', '-o', out / 'run.exe', '-Wl,/STACK:1073741824'])
    print('run', c, t[:1500])


main()
