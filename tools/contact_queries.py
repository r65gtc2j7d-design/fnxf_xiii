#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): the two calls of app/src/cpu/fnxf_xiii_contact_queries.cpp put into the generated code.

In sub_82404AA0, the game's function that moves a character by one step: right before it takes the lock of the physics,
FnxfXiiiContactQuery asks what the body touches with other threads beside it; 1 (nothing): on behind the place where the lock is
given back, 0: the code as generated. Right after that place, FnxfXiiiContactQueryEnd (for its diagnostic).
In the one function that takes the physics' own lock (a critical section): FnxfXiiiContactInnerTaken once it is taken.
The game's functions the question needs are handed over here, so that the app's sources do not name them: they keep
args_in_registers (tools/args_exclude.py). Stops when the generated text is not the one this was written for. A second run changes
nothing. Before vec_locals.py, which has to see the call.
  python tools/contact_queries.py --gen app/generated/default
"""
import argparse
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ui_walk import code  # noqa: E402

MARK = '// perf/exact-cpu contact_queries'
C = 'PPCContext &__restrict, uint8_t *'
ASK = ('\t{ ' + MARK + '\n\t\textern uint32_t FnxfXiiiContactQuery(' + C + ', uint32_t, uint32_t, uint32_t, uint32_t,\n'
       '\t\t\tvoid (*)(' + C + '), uint64_t (*)(' + C + ', uint64_t, uint64_t, uint64_t),\n'
       '\t\t\tvoid (*)(' + C + '), uint64_t (*)(' + C + ', uint64_t, uint64_t));\n'
       '\t\tr11.u64 = FnxfXiiiContactQuery(ctx, base, ctx.r3.u32, r29.u32, r27.u32, r26.u32, __imp__sub_82402450, __fast_sub_828A7138, sub_82226FB0, '
       '__fast_sub_828C1BC0);\n\t}\n'
       '\tr23.s64 = 0;\n\tr15.s64 = 0;\n\tif (r11.u32 != 0) goto loc_82404C84;\n')
END = ('\t{ ' + MARK + '\n\t\textern void FnxfXiiiContactQueryEnd(uint8_t *, uint32_t);\n\t\tFnxfXiiiContactQueryEnd(base, r15.u32);\n\t}\n'
       'loc_82404C84:\n')
# around the lock (comments left out), and what the code between it and its release does with the registers the calls take and leave
BEFORE = ('REX_STORE_U32(ctx.r1.u32 + 812, ctx.r10.u32); ctx.r10.s64 = ctx.r1.s64 + 96; r27.u64 = ctx.r9.u64;',
          'r26.u64 = ctx.r10.u64;', 'r30.s64 = -2101411840;', 'r29.u64 = ctx.r3.u64;', 'ctx.r3.u64 = REX_LOAD_U32(r30.u32 + -14316);')
LOCK = ('ctx.lr = 0x82404B24; sub_8222C6E0(ctx, base); r23.s64 = 0; ctx.r5.u64 = r27.u64; ctx.r4.u64 = r29.u64; ctx.r3.s64 = ctx.r1.s64 + 84; '
        'r15.u64 = r23.u64; ctx.lr = 0x82404B3C; __imp__sub_82402450(ctx, base); r11.u64 = REX_LOAD_U32(ctx.r1.u32 + 84); '
        'cr6.compare<uint32_t>(r11.u32, 0, xer); if (cr6.eq) goto loc_82404B98; REX_STORE_U32(ctx.r1.u32 + 80, r11.u32); ctx.r7.s64 = 0; '
        'ctx.r6.s64 = ctx.r1.s64 + 80; ctx.r5.s64 = ctx.r1.s64 + 96; ctx.r4.u64 = r27.u64; ctx.r3.s64 = ctx.r1.s64 + 120; '
        'r31.s64 = r29.s64 + 68; ctx.lr = 0x82404B68; __imp__sub_828A80B8(ctx, base);')
UNLOCK = 'ctx.r3.u64 = r31.u64; REX_STORE_U64_CB(12, r31.u32 + 16, r23.u64); ctx.lr = 0x82404C84; sub_8243DA78(ctx, base); r11.s64 = -2113601536;'
AT = '\t// bl 0x8222c6e0\n\tctx.lr = 0x82404B24;\n'
AFTER = '\tctx.lr = 0x82404C84;\n\tsub_8243DA78(ctx, base);\n'
# the one function that takes the physics' own lock (a critical section), and a few others of the same library
INNER = 'extern "C" void __fast_sub_828FC0E0(PPCContext& __restrict ctx, uint8_t* base) {\n'
INNER_CALL = '\t__imp__RtlEnterCriticalSection(ctx, base);\n'
INNER_NEW = ('\t{ ' + MARK + '\n\t\textern void FnxfXiiiContactInnerTaken(uint8_t *, uint32_t);\n\t\tconst uint32_t lock = ctx.r3.u32;\n\t'
             + INNER_CALL + '\t\tFnxfXiiiContactInnerTaken(base, lock);\n\t}\n')
GIVEN = ('sub_82402450', 'sub_82226FB0', '__fast_sub_828A7138', '__fast_sub_828C1BC0')  # each file declares only what it calls itself


def declarations(gen):
    found = {}
    for path in glob.glob(os.path.join(gen, '*_funcs*.h')):
        with open(path, encoding='utf-8') as f:
            for l in f:
                m = re.search(r'\b((?:__fast_)?sub_[0-9A-F]{8})\b', l)
                if m and m[1] in GIVEN and l.endswith(';\n'):
                    found.setdefault(m[1], l)
    if len(found) != len(GIVEN):
        sys.exit('contact_queries: not declared anywhere: %s' % ' '.join(set(GIVEN) - set(found)))
    return MARK + '\n' + ''.join(found[n] for n in GIVEN)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    a = ap.parse_args()
    done = inner = 0
    for path in glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')):
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        if (at := text.find(INNER)) >= 0:
            end, inner = text.index('\n}\n', at), inner + 1
            old = text[at:end]
            if MARK not in old:
                if old.count(INNER_CALL) != 1 or code(old[len(INNER):]) != ('REX_FUNC_PROLOGUE(); asm volatile("" ::: "memory"); '
                                                                            '__imp__RtlEnterCriticalSection(ctx, base); return;'):
                    sys.exit('contact_queries: the function that takes the lock of the physics is not the text this pass was written for')
                text = text[:at] + old.replace(INNER_CALL, INNER_NEW) + text[end:]
                with open(path, 'w', encoding='utf-8', newline='') as f:
                    f.write(text)
                print('contact_queries:', os.path.basename(path), '(the lock of the physics)')
        m = re.search(r'^DEFINE_REX_FUNC\(sub_82404AA0\) \{\n.*?^\}\n', text, re.S | re.M)
        if not m:
            continue
        old, done = m.group(0), done + 1
        if MARK in old:
            continue
        flat = code(old)
        # store_cards.py has its marks on the stores
        plain = re.sub(r'REX_STORE_U(\d+)_CB?\((?:\d+, )?', r'REX_STORE_U\1(', flat)
        want = [re.sub(r'REX_STORE_U(\d+)_CB?\((?:\d+, )?', r'REX_STORE_U\1(', x) for x in BEFORE + (LOCK, UNLOCK)]
        if any(plain.count(x) != 1 for x in want) or old.count(AT) != 1 or old.count(AFTER) != 1 or 'loc_82404C84' in old:
            sys.exit('contact_queries: sub_82404AA0 is not the text this pass was written for')
        new = old.replace(AT, ASK + AT).replace(AFTER, AFTER + END)
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(text[:m.start()] + declarations(a.gen) + new + text[m.end():])
        print('contact_queries:', os.path.basename(path))
    if done != 1 or inner != 1:
        sys.exit('contact_queries: sub_82404AA0 found %d times, the lock of the physics %d' % (done, inner))


if __name__ == '__main__':
    main()
