#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): loads from the executable's read-only data as constants (tools/ro_constants.py's idea, over the
control flow and on this tree's forms: arguments in registers, REX_LOAD_F32).

The game keeps its float literals, vector masks and tables of switch bounds in .rdata and loads them through an address it
builds with `lis` / `addi`: a load, a byte swap and a conversion for a number that never changes. .rdata is read-only in the
executable and nothing in app/ or sdk/ writes it; fnxf_xiii_diag_ro_check compares it with the image while the game runs
(fnxf_xiii_ro_data.h, written next to the code: where it lies and the sum of its bytes).

Per function, a forward must data flow of the general registers that hold a known constant (lis, addi, ori, mr, and an integer
already folded), joined at labels, a register forgotten at any other write and ctx.rN at any call. A load whose address is then
known and lies wholly in .rdata, outside the XEX's import records (words the loader writes), becomes
REX_RO_*(the address as written, the address, the value). A NaN stays a load (the conversion would quiet it at another moment).
-DREX_RO_CONSTANTS_OFF: the loads as before. -DREX_RO_CONSTANTS_CHECK (tools/args_difftest): the loads as before, and every
address computed is compared with the constant one.

  python tools/ro_loads.py --gen app/generated/default --image out/default_image.bin [--xex app/assets/default.xex] [--restore]
"""
import argparse
import concurrent.futures
import glob
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ro_constants as rc  # noqa: E402

R = r'(?:ctx\.)?r\d+'
START = re.compile(r'^(?:DEFINE_REX_FUNC\(\w+\)|extern "C" \w+ __fast_\w+\(.*\)) \{$')
LABEL = re.compile(r'^(loc_\w+):')
GOTO = re.compile(r'\bgoto (loc_\w+);')
CONST = re.compile(r'^(%s)\.s64 = (-?\d+);$' % R)
ADDI = re.compile(r'^(%s)\.s64 = (%s)\.s64 \+ (-?\d+);$' % (R, R))
ORI = re.compile(r'^(%s)\.u64 = (%s)\.u64 \| (\d+);$' % (R, R))
MOVE = re.compile(r'^(%s)\.u64 = (%s)\.u64;$' % (R, R))
LFS = re.compile(r'REX_LOAD_F32\((%s)\.u32 \+ (-?\d+)\)' % R)
INT = re.compile(r'^(?:(%s)|(?:ctx\.)?f\d+)\.u64 = REX_LOAD_U(8|16|32|64)\((%s)\.u32 \+ (-?\d+)\);$' % (R, R))
EA1 = re.compile(r'^ea = \((%s)\.u32\) & ~0xF;$' % R)
EA2 = re.compile(r'^ea = \((%s)\.u32 \+ (%s)\.u32\) & ~0xF;$' % (R, R))
VECTOR = 'REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea)))'
MENTION = re.compile(r'(?<![\w.])(%s)(?!\d)(\.\w+)?(\s*(?:[-+*/|&^%%]|<<|>>)?=(?!=))?' % R)
CALL = re.compile(r'\(ctx, base|REX_CALL_INDIRECT|ppc_trap|\(ctx\)')
BACK = re.compile(r'REX_RO_([FU]\d+)\(((?:ctx\.)?r\d+\.u32 \+ -?\d+), 0x\w+, \w+\)')
BACKV = re.compile(r'REX_RO_V128\(ea, 0x\w+, \w+, \w+\)')
MARKER = '// perf/exact-cpu: loads of the read-only data as constants (tools/ro_loads.py)'
MACROS = MARKER + '''
#if defined(REX_RO_CONSTANTS_CHECK)
#define REX_RO_AT(e, a) (uint32_t(e) == (a) ? uint32_t(e) : RexRoMismatch(uint32_t(e), (a)))
#define REX_RO_F32(e, a, v) REX_LOAD_F32(REX_RO_AT(e, a))
#define REX_RO_U8(e, a, v) REX_LOAD_U8(REX_RO_AT(e, a))
#define REX_RO_U16(e, a, v) REX_LOAD_U16(REX_RO_AT(e, a))
#define REX_RO_U32(e, a, v) REX_LOAD_U32(REX_RO_AT(e, a))
#define REX_RO_U64(e, a, v) REX_LOAD_U64(REX_RO_AT(e, a))
#define REX_RO_V128(e, a, hi, lo) REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(REX_RO_AT(e, a))))
#elif defined(REX_RO_CONSTANTS_OFF)
#define REX_RO_F32(e, a, v) REX_LOAD_F32(e)
#define REX_RO_U8(e, a, v) REX_LOAD_U8(e)
#define REX_RO_U16(e, a, v) REX_LOAD_U16(e)
#define REX_RO_U32(e, a, v) REX_LOAD_U32(e)
#define REX_RO_U64(e, a, v) REX_LOAD_U64(e)
#define REX_RO_V128(e, a, hi, lo) REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(e)))
#else
#define REX_RO_F32(e, a, v) std::bit_cast<float>(uint32_t(v))
#define REX_RO_U8(e, a, v) uint8_t(v)
#define REX_RO_U16(e, a, v) uint16_t(v)
#define REX_RO_U32(e, a, v) uint32_t(v)
#define REX_RO_U64(e, a, v) uint64_t(v)
#define REX_RO_V128(e, a, hi, lo) simde_mm_set_epi64x(int64_t(hi), int64_t(lo))
#endif
// end of ro_loads.py
'''
NEAR = re.compile(r'\.s64 = -211[1234]\d{6};')  # 82000000 to 82210000
TOP = None  # a block not reached yet


def nan32(v):
    return (v & 0x7F800000) == 0x7F800000 and v & 0x7FFFFF


def nan64(v):
    return (v & 0x7FF0000000000000) == 0x7FF0000000000000 and v & 0xFFFFFFFFFFFFF


class Pass:
    def __init__(self, image, records):
        self.image, self.records = image, records
        self.ranges, self.base = rc.read_only_ranges(image)
        self.n = dict(f32=0, f64=0, ints=0, vectors=0)

    def word(self, a, size):
        a &= 0xFFFFFFFF
        if any(((a + k) & ~3) in self.records for k in range(size)):
            return None
        for lo, hi in self.ranges:
            if lo <= a and a + size <= hi:
                return a, int.from_bytes(self.image[a - self.base:a - self.base + size], 'big')
        return None

    def run(self, block, st, out=None):
        """The state after a block of (index, statement, nested); with `out`, {index: new statement}."""
        st, ea = dict(st), None
        for i, s, nested in block:
            if s.startswith('ea = '):
                m, v = EA1.match(s), None
                if m:
                    v = st.get(m[1])
                else:
                    m = EA2.match(s)
                    if m and m[1] in st and m[2] in st:
                        v = st[m[1]] + st[m[2]]
                ea = None if v is None or nested else v & 0xFFFFFFF0
                continue
            if nested:
                self.kill(s, st)
                continue
            if ea is not None and VECTOR in s and not s.startswith('REX_CARD'):
                c = self.word(ea, 16)
                if c and out is not None:
                    out[i] = s.replace(VECTOR, 'REX_RO_V128(ea, 0x%08X, 0x%016Xull, 0x%016Xull)' % (c[0], c[1] >> 64, c[1] & (1 << 64) - 1))
                    self.n['vectors'] += 1
            m = CONST.match(s)
            if m:
                st[m[1]] = int(m[2])
                continue
            m = ADDI.match(s) or ORI.match(s)
            if m:
                if m[2] in st:
                    st[m[1]] = st[m[2]] + int(m[3]) if '+' in s else st[m[2]] | int(m[3])
                else:
                    st.pop(m[1], None)
                continue
            m = MOVE.match(s)
            if m:
                if m[2] in st:
                    st[m[1]] = st[m[2]]
                else:
                    st.pop(m[1], None)
                continue
            m = INT.match(s)
            if m:
                c = self.word(st[m[3]] + int(m[4]), int(m[2]) // 8) if m[3] in st else None
                if c and not m[1] and nan64(c[1]):
                    c = None
                if c and out is not None:
                    out[i] = s[:s.index('REX_LOAD')] + 'REX_RO_U%s(%s.u32 + %s, 0x%08X, 0x%Xu%s);' % (
                        m[2], m[3], m[4], c[0], c[1], 'll' if m[2] == '64' else '')
                    self.n['ints' if m[1] else 'f64'] += 1
                if m[1]:
                    if c:
                        st[m[1]] = c[1]
                    else:
                        st.pop(m[1], None)
                continue
            m = LFS.search(s)
            if m and m[1] in st and out is not None:
                c = self.word(st[m[1]] + int(m[2]), 4)
                if c and not nan32(c[1]):
                    out[i] = s.replace(m[0], 'REX_RO_F32(%s.u32 + %s, 0x%08X, 0x%08Xu)' % (m[1], m[2], c[0], c[1]))
                    self.n['f32'] += 1
            self.kill(s, st)
        return st

    @staticmethod
    def kill(s, st):
        for m in MENTION.finditer(s):
            if m[1] in st and (m[3] or not m[2]):
                del st[m[1]]
        if CALL.search(s):
            for k in [k for k in st if k.startswith('ctx.')]:
                del st[k]

    def function(self, lines, lo, hi):
        """{line: new text} for the body lines[lo:hi]."""
        flow = blocks_of(lines, lo, hi)
        if flow is None:
            return {}
        ins = forward(flow, {}, lambda b, st: self.run(b, st), lambda x, o: {r: v for r, v in x.items() if o.get(r, ()) == v})
        out = {}
        for b, st in zip(flow[0], ins):
            if st is not TOP:
                self.run(b, st, out)
        return out


def blocks_of(lines, lo, hi):
    """(blocks, successors) of the function body lines[lo:hi]: a block is [(line, statement, nested)], nested when it is inside
    braces or opens or closes some. None when a goto has no label."""
    blocks, names, gotos, fall = [[]], {}, [[]], [True]

    def new():
        blocks.append([])
        gotos.append([])
        fall.append(True)
    for i in range(lo, hi):
        l = lines[i]
        m = LABEL.match(l)
        if m:
            new()
            names[m[1]] = len(blocks) - 1
            continue
        s = l.strip()
        if not s or s.startswith('//'):
            continue
        blocks[-1].append((i, s, not l.startswith('\t') or l[1:2] in '\t ' or s[-1] == '{' or s[0] == '}'))
        g = GOTO.findall(s)
        if g:
            gotos[-1] += g
            fall[-1] = not l.startswith('\tgoto ')
            new()
        elif l.startswith('\treturn'):
            fall[-1] = False
            new()
    if any(g not in names for x in gotos for g in x):
        return None
    return blocks, [[names[g] for g in gotos[b]] + ([b + 1] if fall[b] and b + 1 < len(blocks) else []) for b in range(len(blocks))]


def forward(flow, entry, run, meet):
    """The state before each block (TOP: not reached), to a fixed point: run(block, state) gives the one after it."""
    blocks, succ = flow
    ins, work = [TOP] * len(blocks), [0]
    ins[0] = entry
    while work:
        b = work.pop()
        o = run(blocks[b], ins[b])
        for t in succ[b]:
            k = o if ins[t] is TOP else meet(ins[t], o)
            if ins[t] is TOP or k != ins[t]:
                ins[t] = k.copy()
                work.append(t)
    return ins


def restore(text):
    return BACKV.sub(VECTOR, BACK.sub(r'REX_LOAD_\1(\2)', text))


def init(image, xex):
    global PASS
    PASS = Pass(open(image, 'rb').read(), rc.import_records(xex))


def one_file(path, back):
    """(constants there before, whether the file changed, the new ones by kind)"""
    PASS.n = dict.fromkeys(PASS.n, 0)
    with open(path, encoding='utf-8', newline='') as f:
        old = f.read()
    if back:
        new, there = restore(old), 0
    else:
        lines, start, there = old.split('\n'), None, 0
        for i, l in enumerate(lines):
            if l.startswith('\t'):
                there += 'REX_RO_' in l
            elif START.match(l):
                start = i + 1
            elif l == '}' and start:
                # An address in .rdata starts from a `lis` of its upper half.
                if any(NEAR.search(x) for x in lines[start:i]):
                    for k, s in PASS.function(lines, start, i).items():
                        x = lines[k]
                        lines[k] = x[:len(x) - len(x.lstrip())] + s
                start = None
        new = '\n'.join(lines)
    if new != old:
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(new)
    return there, new != old, PASS.n


def ro_data(image, p):
    """The header fnxf_xiii_diag_ro_check reads: the largest read-only range after its import records, and its sum."""
    lo, end = max(p.ranges, key=lambda r: r[1] - r[0])
    lo = (max([r + 4 for r in p.records if lo <= r < end], default=lo) + 7) & ~7
    n = (end - lo) // 8
    total = 0
    for i, w in enumerate(struct.unpack_from('<%dQ' % n, image, lo - p.base)):
        total = (total ^ w) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return ('// tools/ro_loads.py: the read-only data the constants come from (after the import records) and its sum: over its\n'
            '// 64-bit words as they lie, sum = (sum ^ word) * 0x100000001B3, from 0.\n#pragma once\n#include <cstdint>\n'
            'inline constexpr uint32_t kRoDataFirst = 0x%08Xu, kRoDataWords = %du;\n'
            'inline constexpr uint64_t kRoDataSum = 0x%016Xull;\n' % (lo, n, total))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--image', required=True)
    ap.add_argument('--xex', default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'app', 'assets', 'default.xex'))
    ap.add_argument('--restore', action='store_true', help='put the loads back')
    a = ap.parse_args()
    image = open(a.image, 'rb').read()
    p = Pass(image, rc.import_records(a.xex))
    pch = glob.glob(os.path.join(a.gen, '*_pch.h'))[0]
    text = open(pch, encoding='utf-8', newline='').read()
    m = re.search(r'#define REX_IMAGE_SIZE (0x[0-9A-Fa-f]+)', text)
    if not m or int(m[1], 16) != len(image) or not p.ranges:
        sys.exit('ERROR (post-codegen patch): ro_loads: %s is not the image this code was generated from' % a.image)
    already = files = 0
    paths = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')))
    with concurrent.futures.ProcessPoolExecutor(min(6, os.cpu_count() or 1), initializer=init, initargs=(a.image, a.xex)) as pool:
        for there, changed, n in pool.map(one_file, paths, [a.restore] * len(paths), chunksize=4):
            already += there
            files += changed
            for k in p.n:
                p.n[k] += n[k]
    if a.restore:
        print('ro_loads: put back in %d files' % files)
        return
    if MARKER not in text:
        with open(pch, 'w', encoding='utf-8', newline='') as f:
            f.write(text.rstrip('\n') + '\n' + MACROS)
    elif MACROS not in text:
        k = text.index(MARKER)
        e = text.index('// end of ro_loads.py\n', k) + len('// end of ro_loads.py\n')
        with open(pch, 'w', encoding='utf-8', newline='') as f:
            f.write(text[:k] + MACROS + text[e:])
    with open(os.path.join(a.gen, 'fnxf_xiii_ro_data.h'), 'w', encoding='utf-8', newline='') as f:
        f.write(ro_data(image, p))
    print('ro_loads: %d single, %d double, %d integer and %d vector loads of read-only data are constants (%s), %d there before, '
          '%d files changed' % (p.n['f32'], p.n['f64'], p.n['ints'], p.n['vectors'],
                                ', '.join('%08X-%08X' % r for r in p.ranges), already, files))


if __name__ == '__main__':
    main()
