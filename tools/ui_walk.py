#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): the two calls of app/src/cpu/fnxf_xiii_ui_walk.cpp put into the generated code.

(Declared inside extern "C" functions: C linkage.) sub_82585A68, right before its loop over the movie's elements: FnxfXiiiUiWalk does the loop's work, or returns 0 and the
loop runs as generated (fnxf_xiii_native_ui_walk off). sub_82585F18, its only caller, at its start: what the walk keeps is
forgotten. The three functions must keep
args_in_registers: no address of theirs in the app's sources (tools/args_exclude.py). Stops when the generated text is not the one this was written for. A second run changes nothing.
  python tools/ui_walk.py --gen app/generated/default
"""
import argparse
import glob
import os
import re
import sys

MARK = '// perf/exact-cpu ui_walk'
WALK = ('\t{ ' + MARK + '\n\t\textern uint64_t FnxfXiiiUiWalk(PPCContext &__restrict, uint8_t *, uint32_t, uint32_t, uint64_t,\n'
        '\t\t\tuint64_t (*)(PPCContext &__restrict, uint8_t *, uint64_t, uint64_t, uint64_t));\n'
        '\t\tif (const uint64_t walked = FnxfXiiiUiWalk(ctx, base, r28.u32, r31.u32, 0x82585B08, __fast_sub_82584E08)) {\n'
        '\t\t\tr31.u64 = uint32_t(walked);\n\t\t\tgoto loc_82585B6C;\n\t\t}\n\t}\n')
FORGET = '\t{ ' + MARK + '\n\t\textern void FnxfXiiiUiWalkForget();\n\t\tFnxfXiiiUiWalkForget();\n\t}\n'
# the loop this replaces, comments left out: registers it takes and leaves
LOOP = ('r30.u64 = r9.u64; loc_82585AF4: r24.u64 = REX_LOAD_U32(r30.u32 + 0); r5.s64 = 0; r3.u64 = r27.u64; '
        'r4.u64 = r24.u64; lr = 0x82585B08; r3.u64 = __fast_sub_82584E08(ctx, base, r4.u64, r5.u64, lr); '
        'r11.u64 = REX_LOAD_U32(r24.u32 + 0); r31.u64 = r3.u64 + r31.u64;')
AFTER = 'loc_82585B6C: r11.s64 = r31.s64 + 15; r7.s64 = 0; r11.u64 = (r11.u32 & 0xFFFFFFF0u); r10.u64 = r11.u64;'


def code(text):
    lines = (l.split('//')[0].strip() for l in text.split('\n'))
    return ' '.join(l for l in lines if l and l != 'REX_PLAIN_BARRIER();')


def body(text, name):
    m = re.search(r'^extern "C" \w+ __fast_%s\([^\n;]*\) \{\n.*?^\}\n' % name, text, re.S | re.M)
    return m


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    a = ap.parse_args()
    done = 0
    for path in glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')):
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        new = text
        m = body(new, 'sub_82585A68')
        if m:
            old = m.group(0)
            if MARK not in old:
                if LOOP not in code(old) or AFTER not in code(old) or old.count('\nloc_82585AF4:\n') != 1:
                    sys.exit('ui_walk: sub_82585A68 is not the text this pass was written for')
                new = new[:m.start()] + old.replace('\nloc_82585AF4:\n', '\n' + WALK + 'loc_82585AF4:\n') + new[m.end():]
            done += 1
        m = body(new, 'sub_82585F18')
        if m:
            old = m.group(0)
            if MARK not in old:
                at = '\tr12.u64 = lr;\n'
                if old.count(at) != 1:
                    sys.exit('ui_walk: sub_82585F18 is not the text this pass was written for')
                new = new[:m.start()] + old.replace(at, at + FORGET) + new[m.end():]
            done += 1
        if new != text:
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
            print('ui_walk:', os.path.basename(path))
    if done != 2:
        sys.exit('ui_walk: %d of 2 functions found' % done)


if __name__ == '__main__':
    main()
