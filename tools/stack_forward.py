#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-31): vectors the game builds on its stack, taken from the registers that hold their words (a
post-codegen pass, run last).

The game's compiler moves floats and integers into a vector register through the stack: four stfs / stw, then lvx of the 16
bytes. The A57 cannot forward four narrow stores to one wide load: the load waits until they have left the store queue.
The words are still in registers, so the vector is made of them (four moves), and the stores stay as they were: guest
memory is the same byte for byte.

Where: a load of 16 bytes at sp + K, K a multiple of 16 (the stack pointer always is: the ABI's rule, and every frame of
the game is a multiple of 16), when each of its four words was written by a 32-bit store at sp + constant (or by an 8-byte
store, or a 16-byte one) on the only path that leads to the load, with nothing since that may write there:
  - a call, a trap, a label (another path) or a change of the stack pointer forgets everything;
  - a store through a register whose value is not known to be sp + constant may point at the stack: it forgets everything too.
No other thread writes a thread's live frame.

  python tools/stack_forward.py --gen app/generated/default [--check] [--list FILE]
  python tools/stack_forward.py --gen app/generated/default --restore
-DREX_STACK_FORWARD_OFF: the loads as they were. -DREX_STACK_FORWARD_CHECK: both, compared (tests on the PC).
"""
import argparse
import collections
import glob
import os
import re
import sys
from concurrent.futures import ProcessPoolExecutor

R = r'(?:ctx\.)?r\d+|sp'
HEAD = re.compile(r'^(?:DEFINE_REX_FUNC\(\w+\)|extern "C" \w+ __fast_\w+\(PPCContext& __restrict ctx, .*\)) \{$')
SETSP = re.compile(r'^(%s)\.[su]64 = (?:ctx\.r1|sp|(%s))\.[su]64 \+ (-?\d+);$' % (R, R))
SETK = re.compile(r'^(%s)\.[su]64 = (-?\d+);$' % R)
COPY = re.compile(r'^(%s)\.[su]64 = (%s)\.[su]64;$' % (R, R))
WRITES = re.compile(r'(?<![\w.])(%s)(?:\.\w+)? = (?!=)' % R)
EA = re.compile(r'^ea = \((%s)\.u32(?: \+ (%s)\.u32)?\) & ~0xF;$' % (R, R))
LOAD = re.compile(r'^(\s*)simde_mm_store_si128\(\(simde__m128i\*\)((?:ctx\.)?v\d+)\.u8, REX_BSWAP128\(simde_mm_load_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(ea\)\)\)\);(.*)$')
STORE = re.compile(r'REX_(?:MM_)?STORE_U(8|16|32|64)(_CB?)?\((?:\d+, )?(%s)\.u32 \+ (-?\d+), ((?:ctx\.)?\w+)\.(u\d+)\);' % R)
VSTORE = re.compile(r'simde_mm_store_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(ea\), REX_BSWAP128\(simde_mm_load_si128\(\(simde__m128i\*\)(?:ctx\.)?v\d+\.u8\)\)\)')
ANYSTORE = re.compile(r'REX_(?:MM_)?STORE_|REX_RAW_ADDR|REX_PHYS|__sync|__atomic|dcbz|REX_CALL|base \+|base,|\bbase\)')
LOADS_ONLY = re.compile(r'REX_(?:MM_)?LOAD_U\d+\(|REX_RO_\w+\(|REX_TASK_TOUCH\(|REX_PREFETCH')
MACROS = '''
// stack_forward.py: vectors built on the game's stack, taken from the registers that hold their words
#define REX_SF_DECL(n) u32 rex_sf_[n];
#define REX_SF_SET(i, v) rex_sf_[i] = (v);
#define REX_SF_VEC_(a, b, c, d) ({ simde__m128i rex_sf_v_ = simde_mm_cvtsi32_si128(int(d)); rex_sf_v_ = simde_mm_insert_epi32(rex_sf_v_, int(c), 1); \\
  rex_sf_v_ = simde_mm_insert_epi32(rex_sf_v_, int(b), 2); simde_mm_insert_epi32(rex_sf_v_, int(a), 3); })
#if defined(REX_STACK_FORWARD_OFF)
#define REX_SF_LOAD(a, b, c, d, load) load
#elif defined(REX_STACK_FORWARD_CHECK)
extern "C" void RexStackForwardMismatch(const char* function);
#define REX_SF_LOAD(a, b, c, d, load) ({ const simde__m128i rex_sf_l_ = load, rex_sf_m_ = REX_SF_VEC_(rex_sf_[a], rex_sf_[b], rex_sf_[c], rex_sf_[d]); \\
  if (simde_mm_movemask_epi8(simde_mm_cmpeq_epi8(rex_sf_l_, rex_sf_m_)) != 0xFFFF) RexStackForwardMismatch(__func__); rex_sf_m_; })
#else
#define REX_SF_LOAD(a, b, c, d, load) REX_SF_VEC_(rex_sf_[a], rex_sf_[b], rex_sf_[c], rex_sf_[d])
#endif
// stack_forward.py end
'''


def work(lines, at, end, count):
    """Edits of one function: {line: text}."""
    regs, slots, edits, wanted = {}, {}, {}, []
    ea = None
    vecs = 0

    def forget():
        slots.clear()

    def name(r):
        return 'sp' if r in ('sp', 'ctx.r1') else r
    for i in range(at, end):
        s = lines[i].strip()
        if not s or s.startswith('//'):
            continue
        k = s.find(' // ')
        if k > 0:
            s = s[:k].rstrip()
        s = re.sub(r'^REX_CARD\(ea\), |^REX_TASK_TOUCH\([^()]*\); ', '', s)
        if s[-1] == ':' or s == '}' or s.startswith(('switch', 'case', 'default')):
            forget()
            regs.clear()
            ea = None
            continue
        if s.startswith('if (') and s[-1] == '{':
            forget()
            regs.clear()
            continue
        if m := EA.match(s):
            a, b = name(m.group(1)), name(m.group(2)) if m.group(2) else None
            va = (1, 0) if a == 'sp' else regs.get(a)
            vb = (0, 0) if b is None else (1, 0) if b == 'sp' else regs.get(b)
            ea = (va[0] + vb[0], va[1] + vb[1]) if va and vb else None
            continue
        if re.match(r'^ea = ', s):
            ea = None
            if 'STORE' not in s:
                continue
        if m := LOAD.match(lines[i]):
            if ea and ea[0] == 1 and ea[1] % 16 == 0:
                count['loads at sp + constant'] += 1
                w = [slots.get(ea[1] + 4 * n) for n in range(4)]
                if None not in w:
                    wanted.append((i, m, w))
                    count['forwarded'] += 1
                elif any(w):
                    count['part of the words known'] += 1
            continue
        if VSTORE.search(s):
            if ea and ea[0] == 1:
                for n in range(-3, 16):
                    slots.pop((ea[1] & ~15) + n, None)
            elif ea is None or ea[0] == 0:
                if slots:
                    count['forgotten: vector store elsewhere'] += 1
                forget()
            continue
        if m := STORE.search(s):
            size, base, off = int(m.group(1)) // 8, name(m.group(3)), int(m.group(4))
            v = (1, 0) if base == 'sp' else regs.get(base)
            if len(re.findall(r'STORE_U', s)) > 1:
                forget()
            elif v and v[0] == 1:
                p = v[1] + off
                for n in range(-3, size):
                    slots.pop(p + n, None)
                if size == 4 and m.group(6) == 'u32' and not m.group(2) and p % 4 == 0:
                    slots[p] = (i, m)
            elif v is None or v[0] == 0:
                if slots:
                    count['forgotten: store elsewhere'] += 1
                forget()
        elif ANYSTORE.search(LOADS_ONLY.sub('', s)):
            forget()
            if 'ctx, base' in s or 'REX_CALL' in s:
                regs.clear()
        for r in WRITES.findall(s):
            r = name(r)
            if r == 'sp':
                forget()
                regs.clear()
        if m := SETSP.match(s):
            src = name(m.group(2)) if m.group(2) else 'sp'
            v = (1, 0) if src == 'sp' else regs.get(src)
            d = name(m.group(1))
            if d != 'sp':
                regs[d] = (v[0], v[1] + int(m.group(3))) if v else None
        elif m := SETK.match(s):
            regs[name(m.group(1))] = (0, int(m.group(2)))
        elif m := COPY.match(s):
            regs[name(m.group(1))] = (1, 0) if name(m.group(2)) == 'sp' else regs.get(name(m.group(2)))
        else:
            for r in WRITES.findall(s):
                regs.pop(name(r), None)
    return wanted


def one(job):
    path, write = job
    text = open(path, encoding='utf-8').read()
    lines = text.split('\n')
    count, listed = collections.Counter(), []
    i, n = 0, len(lines)
    while i < n:
        if not (lines[i][:1] in ('D', 'e') and HEAD.match(lines[i])):
            i += 1
            continue
        j = i + 1
        while lines[j] != '}':
            j += 1
        wanted = work(lines, i + 1, j, count)
        if wanted:
            top = i + 1
            assert lines[top].lstrip().startswith('REX_FUNC_PROLOGUE();')
            number = {}
            for _, _, w in wanted:
                for at, m in w:
                    number.setdefault(at, len(number))
            for at, m, w in wanted:
                load = 'REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea)))'
                assert load in lines[at]
                lines[at] = lines[at].replace(load, 'REX_SF_LOAD(%s, %s)' % (', '.join(str(number[x[0]]) for x in w), load))
                listed.append('%s:%d %s' % (os.path.basename(path), at + 1, lines[i][:60]))
            done = set()
            for _, _, w in wanted:
                for at, m in w:
                    if at not in done:
                        done.add(at)
                        lines[at] += ' REX_SF_SET(%d, %s.u32)' % (number[at], m.group(5))
            lines[top] += ' REX_SF_DECL(%d)' % len(number)
            count['functions'] += 1
        i = j + 1
    new = '\n'.join(lines)
    if new != text:
        if restore_text(new) != text:
            sys.exit('stack_forward: %s could not be restored: nothing written there' % path)
        if write:
            open(path, 'w', encoding='utf-8', newline='\n').write(new)
    return count, listed


def restore_text(text):
    if 'REX_SF_' not in text:
        return text
    text = re.sub(r' REX_SF_(?:DECL\(\d+\)|SET\(\d+, [\w.]+\))', '', text)
    return re.sub(r'REX_SF_LOAD\(\d+, \d+, \d+, \d+, (REX_BSWAP128\(simde_mm_load_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(ea\)\)\))\)', r'\1', text)


def restore(path):
    text = open(path, encoding='utf-8').read()
    new = restore_text(text.replace(MACROS, ''))
    if new != text:
        open(path, 'w', encoding='utf-8', newline='\n').write(new)
    return new != text


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--check', action='store_true', help='count, write nothing')
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--list')
    ap.add_argument('-j', type=int, default=min(6, os.cpu_count() or 1))
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp[._]*.cpp')))
    pch = glob.glob(os.path.join(a.gen, '*_pch.h'))[0]
    with ProcessPoolExecutor(a.j) as pool:
        if a.restore:
            print('stack_forward: %d files as before the pass' % sum(pool.map(restore, files + [pch], chunksize=4)))
            return
        text = open(pch, encoding='utf-8').read()
        if MACROS in text:
            sys.exit('stack_forward: the tree has had this pass: --restore first')
        count, listed = collections.Counter(), []
        for c, l in pool.map(one, [(p, not a.check) for p in files], chunksize=4):
            count += c
            listed += l
    if not a.check:
        open(pch, 'w', encoding='utf-8', newline='\n').write(text + MACROS)
    if a.list:
        open(a.list, 'w').write('\n'.join(listed))
    print('stack_forward: ' + ', '.join('%d %s' % (v, k) for k, v in count.most_common()))


if __name__ == '__main__':
    main()
