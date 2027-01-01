#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): vrefp / vrsqrtefp of a vector whose four words are the same, computed once.

The game normalises with vmsum3fp128 (the sum in the four words), vrsqrtefp and a Newton step: the estimate is asked for four
equal numbers. Its code here is integer work with table lookups, done per word. This pass proves, over each function's control
flow, which registers hold one word four times (a dot product, a splat, a constant, and any word by word operation of such
registers), and writes the call of an estimate of one as rex::ppc::vmx_*_splat_ps (sdk/include/rex/ppc/vmx_fp.h: the first
word's estimate copied; the same bits). A register is forgotten at any write this does not know, a ctx register at any call.
-DREX_VEC_SPLATS_OFF: the calls as before. -DREX_VEC_SPLATS_CHECK (tools/args_difftest): as before, and the four words are compared.

  python tools/vec_splats.py --gen app/generated/default [--restore]
"""
import argparse
import concurrent.futures
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ro_loads import CALL, START, TOP, blocks_of, forward  # noqa: E402

DEF = re.compile(r'^simde_mm_store_(?:ps|si128)\((?:\(simde__m128i\*\))?((?:ctx\.)?v\d+)\.\w+, (.*)\);$')
LOAD = re.compile(r'^simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?((?:ctx\.)?v\d+)\.\w+\)$')
COPY = re.compile(r'^((?:ctx\.)?v\d+) = ((?:ctx\.)?v\d+);$')
READ = re.compile(r'simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?(?:ctx\.)?v\d+\.\w+\)')
MENTION = re.compile(r'(?<![\w.])((?:ctx\.)?v\d+)\b')
EST = re.compile(r'rex::ppc::vmx_(re|rsqrte)_ps\(simde_mm_load_ps\(((?:ctx\.)?v\d+)\.f32\)\)')
RO = re.compile(r'^REX_RO_V128\(ea, 0x\w+, 0x(\w{8})(\w{8})ull, 0x(\w{8})(\w{8})ull\)$')
NUMBER = re.compile(r'^(?:int\()?-?(?:0x[0-9A-Fa-f]+|\d+)u?\)?$')
MAKES = {'rex::ppc::vmx_dot3_ps', 'rex::ppc::vmx_dot4_ps'}
SET1 = re.compile(r'^simde_mm_set1_(?:epi32|epi16|epi8|ps)$')
PERMUTE = {'simde_mm_shuffle_epi32', 'simde_mm_permute_ps', 'REX_PERMWI'}
# word by word (or finer) functions of vectors: equal words in, equal words out
WORDS = re.compile(r'^(?:simde_mm_(?:add|sub|mul|div|and|or|xor|andnot|cmp\w+|min|max|sqrt)_(?:ps|epi32|epu32|epi16|epu16|epi8|epu8|si128)'
                   r'|simde_mm_(?:castps_si128|castsi128_ps|cvtepi32_ps)|rex::ppc::vmx_(?:madd|nmsub|max|min|re|rsqrte|re_splat|rsqrte_splat)_ps'
                   r'|REX_VSEL)$')


def split(e):
    """(function, [arguments]) of a call that is the whole expression, else None."""
    k = e.find('(')
    if k <= 0 or e[-1] != ')' or not re.match(r'^[\w:]+$', e[:k]):
        return None
    out, depth, start = [], 0, k + 1
    for i in range(k, len(e)):
        c = e[i]
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
            if not depth and i != len(e) - 1:
                return None
        elif c == ',' and depth == 1:
            out.append(e[start:i].strip())
            start = i + 1
    out.append(e[start:-1].strip())
    return e[:k], out


def same(e, st):
    """Whether the four words of the vector expression are proven equal."""
    m = LOAD.match(e)
    if m:
        return m[1] in st
    m = RO.match(e)
    if m:
        return m[1] == m[2] == m[3] == m[4]
    c = split(e)
    if not c:
        return False
    f, a = c
    if f in MAKES or SET1.match(f):
        return True
    if f in PERMUTE:
        return (NUMBER.match(a[1]) is not None and int(a[1], 0) in (0, 0x55, 0xAA, 0xFF)) or same(a[0], st)
    return WORDS.match(f) is not None and all(same(x, st) for x in a)


def step(block, st, out=None):
    st = set(st)
    for i, s, nested in block:
        if out is not None and not nested:
            new = EST.sub(lambda m: 'rex::ppc::vmx_%s_splat_ps(simde_mm_load_ps(%s.f32))' % (m[1], m[2]) if m[2] in st else m[0], s)
            if new != s:
                out[i] = new
        m = None if nested else DEF.match(s)
        if m:
            if same(m[2], st):
                st.add(m[1])
            else:
                st.discard(m[1])
            continue
        m = None if nested else COPY.match(s)
        if m:
            if m[2] in st:
                st.add(m[1])
            else:
                st.discard(m[1])
            continue
        for v in MENTION.findall(READ.sub('', s)):  # anything but a read
            st.discard(v)
        if CALL.search(s):
            st = {v for v in st if not v.startswith('ctx.')}
    return st


def one_file(path, back):
    with open(path, encoding='utf-8', newline='') as f:
        old = f.read()
    n = left = 0
    if back:
        new = re.sub(r'vmx_(re|rsqrte)_splat_ps', r'vmx_\1_ps', old)
    else:
        lines, start = old.split('\n'), None
        for i, l in enumerate(lines):
            if l.startswith('\t'):
                continue
            if START.match(l):
                start = i + 1
            elif l == '}' and start:
                if any('vmx_re_ps' in x or 'vmx_rsqrte_ps' in x for x in lines[start:i]):
                    flow = blocks_of(lines, start, i)
                    out = {}
                    if flow:
                        for b, st in zip(flow[0], forward(flow, set(), step, lambda x, y: x & y)):
                            if st is not TOP:
                                step(b, st, out)
                    for k, s in out.items():
                        lines[k] = lines[k][:len(lines[k]) - len(lines[k].lstrip())] + s
                    n += len(out)
                start = None
        new = '\n'.join(lines)
        left = len(re.findall(r'rex::ppc::vmx_(?:re|rsqrte)_ps\(', new))
    if new != old:
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(new)
    return n, left


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    a = ap.parse_args()
    paths = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')))
    with concurrent.futures.ProcessPoolExecutor(min(6, os.cpu_count() or 1)) as pool:
        r = list(pool.map(one_file, paths, [a.restore] * len(paths), chunksize=4))
    print('vec_splats: %d estimates of four equal words, %d left as they were' % (sum(x[0] for x in r), sum(x[1] for x in r)))


if __name__ == '__main__':
    main()
