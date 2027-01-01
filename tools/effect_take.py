#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): the two calls of app/src/cpu/fnxf_xiii_effect_take.cpp put into the generated code.

The four threads of the visual effects take the effects of a phase off a list, in five loops of four functions. At the top of each
loop FnxfXiiiEffectTake takes the next one (registers as the game's code leaves them, then on behind it), or answers that the
game's code is to do it (fnxf_xiii_native_effect_take off). Once a thread has one, by either way, FnxfXiiiEffectBegin.
Neither uses a floating-point or vector register of the game, so this goes after vec_locals.py. The four functions must keep
args_in_registers: no address of theirs in the app's sources (tools/args_exclude.py). Stops when the generated text is not the one
this was written for. A second run changes nothing.
  python tools/effect_take.py --gen app/generated/default
"""
import argparse
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ui_walk import code  # noqa: E402

MARK = '// perf/exact-cpu effect_take'
FENCE = 'std::atomic_thread_fence(std::memory_order_seq_cst); '
# reading the list's first word by adding nothing to it; then the next node put there if the word still holds that node
ENTER = (FENCE + '%s.u64 = REX_CHECK_GLOBAL_LOCK(); ' + FENCE + 'ctx.msr = (ctx.r13.u32 & 0x8020) | (ctx.msr & ~0x8020); '
         'REX_ENTER_GLOBAL_LOCK(); ')
LEAVE = FENCE + 'ctx.msr = (%s.u32 & 0x8020) | (ctx.msr & ~0x8020); REX_LEAVE_GLOBAL_LOCK(); '
LWARX = 'ea = %s.u32; reserved.u32 = *(uint32_t*)REX_RAW_ADDR(ea); %s.u64 = __builtin_bswap32(reserved.u32); ctx.reserve_valid = 1; '
STWCX = ('ea = %s.u32; cr0.lt = 0; cr0.gt = 0; cr0.eq = ctx.reserve_valid && REX_SYNC_CAS_C(ea, reinterpret_cast<uint32_t*>'
         '(REX_RAW_ADDR(ea)), reserved.s32, __builtin_bswap32(%s.s32)); ctx.reserve_valid = 0; cr0.so = xer.so; ')


def read(p, label):
    return ('loc_%s: ' % label + ENTER % p['r9'] + LWARX % (p['r8'], p['r11']) + '%(r10)s.u64 = %(zero)s.u64 + %(r11)s.u64; ' % p +
            STWCX % (p['r8'], p['r10']) + LEAVE % p['r9'] + 'if (!cr0.eq) goto loc_%s; ' % label)


def swap(p, label, other, join):
    return ('%(r9)s.u64 = REX_LOAD_U32(%(r11)s.u32 + 0); %(r7)s.u64 = %(head)s.u64; ' % p + 'loc_%s: ' % label + ENTER % p['r8'] +
            LWARX % (p['r7'], p['r10']) + 'cr6.compare<int32_t>(%(r10)s.s32, %(r11)s.s32, xer); ' % p +
            'if (!cr6.eq) goto loc_%s; ' % other + STWCX % (p['r7'], p['r9']) + LEAVE % p['r8'] +
            'if (!cr0.eq) goto loc_%s; goto loc_%s; loc_%s: ' % (label, join, other) + STWCX % (p['r7'], p['r10']) + LEAVE % p['r8'] +
            'loc_%s: %s.u64 = %s.u64; cr6.compare<uint32_t>(%s.u32, %s.u32, xer); ' % (join, p['r10'], p['r10'], p['r11'], p['r10']))


def names(form, head, zero):
    p = {r: form + r for r in ('r7', 'r8', 'r9', 'r10')}
    return dict(p, r11='r11', head=head, zero=zero)


# function, phase, registers, the loop's label, the others (reading, swapping, its other way out), behind the swap, the end
LOOPS = (('sub_8274B6A8', 0, names('', 'r28', 'r24'), '8274B720', '8274B724', '8274B754', '8274B778', '8274B780', '8274B7D0'),
         ('sub_8274D028', 2, names('', 'r28', 'r23'), '8274D0A4', '8274D0A8', '8274D0D8', '8274D0FC', '8274D104', '8274D150'),
         ('sub_8274D3B8', 3, names('ctx.', 'r29', 'r19'), '8274D410', '8274D414', '8274D444', '8274D468', '8274D470', '8274D4B0'),
         ('sub_8274D3B8', 4, names('ctx.', 'r25', 'r19'), '8274D57C', '8274D580', '8274D5B0', '8274D5D4', '8274D5DC', '8274D608'))
# the one written otherwise: the word is read before the loop and at its end
ODD, ODD_P = 'sub_8274B7E0', names('', 'r31', 'r27')


def take(p, join, end, tested='\t\t\t\tcr6.compare<uint32_t>(%(r11)s.u32, 0, xer);\n'):
    return (('\t{ ' + MARK + '\n\t\textern uint64_t FnxfXiiiEffectTake(PPCContext &__restrict, uint8_t *, uint32_t);\n'
            '\t\tconst uint64_t took = FnxfXiiiEffectTake(ctx, base, %(head)s.u32);\n'
            '\t\tif (took != ~uint64_t(0)) {\n'
            '\t\t\t%(r11)s.u64 = uint32_t(took);\n'
            '\t\t\tcr0.lt = 0; cr0.gt = 0; cr0.eq = 1; cr0.so = xer.so;\n'
            '\t\t\tctx.msr = 0x8000 | (ctx.msr & ~0x8020);\n\t\t\tctx.reserve_valid = 0;\n'
            '\t\t\tif (took == 0) {\n'
            '\t\t\t\t%(r8)s.u64 = %(head)s.u64; %(r9)s.u64 = 0x8000; %(r10)s.u64 = %(zero)s.u64 + %(r11)s.u64;\n'            + tested) % p + '\t\t\t\tgoto loc_%s;\n\t\t\t}\n' % end +
            '\t\t\t%(r7)s.u64 = %(head)s.u64; %(r8)s.u64 = 0x8000; %(r9)s.u64 = took >> 32; %(r10)s.u64 = %(r11)s.u64;\n' % p +
            '\t\t\tgoto loc_%s;\n\t\t}\n\t}\n' % join)


def begin(p, phase):
    return ('\t{ ' + MARK + '\n\t\textern void FnxfXiiiEffectBegin(PPCContext &__restrict, uint8_t *, uint32_t, uint32_t);\n'
            '\t\tFnxfXiiiEffectBegin(ctx, base, %s.u32, %d);\n\t}\n' % (p['r11'], phase))


def once(text, old, new, what):
    if text.count(old) != 1:
        sys.exit('effect_take: %s: %d times' % (what, text.count(old)))
    return text.replace(old, new)


def behind(text, at, new, what):
    """`new` put after the first line `at` of the text."""
    i = text.find('\n' + at + '\n')
    if i < 0:
        sys.exit('effect_take: %s not found' % what)
    i += len(at) + 2
    return text[:i] + new + text[i:]


def loop(old, name, phase, p, top, reading, swapping, other, join, end):
    want = ('loc_%s: %s.u64 = %s.u64; ' % (top, p['r8'], p['head']) + read(p, reading) +
            '%(r11)s.u64 = %(r11)s.u64; cr6.compare<uint32_t>(%(r11)s.u32, 0, xer); ' % p + 'if (cr6.eq) goto loc_%s; ' % end +
            swap(p, swapping, other, join) + 'if (!cr6.eq) goto loc_%s; ' % top)
    if want not in code(old) + ' ':
        sys.exit('effect_take: %s, loop %s: not the text this pass was written for' % (name, top))
    a = old.index('\nloc_%s:\n' % join)
    body = behind(old[a:], '\tif (!cr6.eq) goto loc_%s;' % top, begin(p, phase), 'the end of loop ' + top)
    old = old[:a] + body
    return once(old, '\nloc_%s:\n\tREX_PLAIN_BARRIER();\n' % top,
                '\nloc_%s:\n\tREX_PLAIN_BARRIER();\n' % top + take(p, join, end), 'loc_' + top)


def odd(old):
    p = ODD_P
    first = '%(r8)s.u64 = %(head)s.u64; ' % p + read(p, '8274B848') + 'goto loc_8274B8E8; loc_8274B868: '
    want = (first + swap(p, '8274B870', '8274B894', '8274B89C') + 'if (!cr6.eq) goto loc_8274B8C8; ',
            'loc_8274B8C8: %(r8)s.u64 = %(head)s.u64; ' % p + read(p, '8274B8CC') + 'loc_8274B8E8: %(r11)s.u64 = %(r11)s.u64; '
            'cr0.compare<int32_t>(%(r11)s.s32, 0, xer); if (!cr0.eq) goto loc_8274B868; ' % p)
    if any(w not in code(old) + ' ' for w in want):
        sys.exit('effect_take: %s: not the text this pass was written for' % ODD)
    t = take(p, '8274B89C', '8274B8E8', '')  # (tested there)
    a = old.index('\nloc_8274B89C:\n')
    old = old[:a] + behind(old[a:], '\tif (!cr6.eq) goto loc_8274B8C8;', begin(p, 1), 'the end of the loop')
    # the second call jumps back to there: what plain_reads.py puts at the head of a loop
    old = once(old, '\nloc_8274B89C:\n', '\nloc_8274B89C:\n\tREX_PLAIN_BARRIER();\n', 'loc_8274B89C')
    old = once(old, '\nloc_8274B848:\n', '\n' + t + 'loc_8274B848:\n', 'loc_8274B848')
    return once(old, '\nloc_8274B8C8:\n', '\nloc_8274B8C8:\n' + t, 'loc_8274B8C8')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    a = ap.parse_args()
    found = {}
    for path in glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')):
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        new = text
        for name in sorted({l[0] for l in LOOPS} | {ODD}):
            m = max(re.finditer(r'^(?:DEFINE_REX_FUNC\(%s\)|extern "C" \w+ __fast_%s\([^\n;]*\)) \{\n.*?^\}\n' % (name, name), new, re.S | re.M),
                    key=lambda m: len(m.group(0)), default=None)
            if not m:
                continue
            old = m.group(0)
            if 'std::atomic_thread_fence' not in old and MARK not in old:
                continue  # (the wrapper of a __fast_ one)
            found[name] = path
            if MARK in old:
                continue
            for l in LOOPS:
                if l[0] == name:
                    old = loop(old, *l)
            if name == ODD:
                old = odd(old)
            new = new[:m.start()] + old + new[m.end():]
        if new != text:
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
            print('effect_take:', os.path.basename(path))
    if len(found) != 4:
        sys.exit('effect_take: %d of 4 functions found' % len(found))


if __name__ == '__main__':
    main()
