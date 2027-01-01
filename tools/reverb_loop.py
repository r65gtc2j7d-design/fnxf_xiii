#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-31): the loop of the game's reverberation (829CA770), said again without its detours.

The recompiled loop goes, for every sample, through some 60 pointers kept on the guest stack (all of them the effect's object plus a
constant), swaps the bytes of some 150 fields of that object, and computes every operation in double before rounding it. This pass reads
the recompiled loop itself, follows every address symbolically, and writes the same operations in the same order with the object's
fields held in local variables for the length of the call, and the products, sums and differences of two singles in single precision
(rounded from double they are the correctly rounded ones; the fused ones stay in double). The delay lines stay in memory.

It is used when the object, the guest stack and the sound buffers are apart and every position is inside its delay line, all checked at
the start (after that, the loop's own masks keep them there); otherwise, and with fnxf_xiii_fast_reverb = false, the game's loop runs.
Generated code: nothing of it goes in the repository, only this script.

  python tools/reverb_loop.py [FILE...]     (default: the recompiled files; a second run changes nothing)
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FUNC = '__fast_sub_829CA770'
MARK = '// (tools/reverb_loop.py)'
R = r'r(\d+)\.(?:u|s)(?:32|64)'


def split(text):
    m = re.search(r'^(?:extern "C" )?uint64_t ' + FUNC + r'\([^;{]*\) \{\r?$', text, re.M)
    if not m:
        return None
    end = text.index('\n}', m.end()) + 2
    return m.start(), end


def translate(body):
    lines = [l.strip() for l in body.splitlines()]
    lines = [l for l in lines if l and not l.startswith('//')]
    loop = lines.index('loc_829CAB78:')
    start = next(i for i, l in enumerate(lines) if l == 'r11.s64 = r31.s64 + 65536;')
    regs, slot = {31: ('o', 0)}, {}
    for l in lines[start:loop]:
        if m := re.fullmatch(R + r' = ' + R + r' \+ (-?\d+);', l):
            s = regs.get(int(m[2]))
            regs[int(m[1])] = (s[0], s[1] + int(m[3])) if s else None
        elif m := re.fullmatch(R + r' = (-?\d+);', l):
            regs[int(m[1])] = ('c', int(m[2]))
        elif m := re.fullmatch(R + r' = REX_LOAD_U32\(sp\.u32 \+ (\d+)\);', l):
            regs[int(m[1])] = slot.get(int(m[2]), ('s%s' % m[2], 0))
        elif m := re.fullmatch(r'REX_STORE_U32\(sp\.u32 \+ (\d+), r(\d+)\.u32\);', l):
            slot[int(m[1])] = regs[int(m[2])]
        elif m := re.fullmatch(r'ctr\.u64 = r(\d+)\.u64;', l):
            count = regs[int(m[1])]
        elif not re.match(r'REX_FM_OLD|(REX_FM_NEW\(.*\) )?f\d+\.f64 = double\(REX_RO_F32', l):
            raise SystemExit('before the loop: ' + l)
    assert count[0] == 's596' and count[1] == 0, count
    first_regs = dict(regs)
    moving = {80: slot[80], 572: slot[572], 580: slot[580]}
    for k in moving:
        slot[k] = ('P%d' % k, 0)
    end = next(i for i, l in enumerate(lines) if i > loop and l.startswith('if (!cr6.gt) goto loc_829CB6EC'))
    tail = lines[end:]
    out, n = [], [0]
    fields, read, written = {}, set(), set()   # offset -> 'f' or 'i'
    flt = {k: 'f%d' % k for k in (0, 9, 10, 11, 12, 31)}
    ints, temp, masks, bounds = {}, None, {}, {}
    ea = None

    def new(kind, text):
        n[0] += 1
        out.append('const %s v%d = %s;' % (kind, n[0], text))
        return 'v%d' % n[0]

    def field(off, kind, write):
        assert fields.setdefault(off, kind) == kind, off
        if write:
            written.add(off)
        else:
            read.add(off)
        return '%s%d' % ('F' if kind == 'f' else 'I', off)

    def get(r):
        v = ints.get(r, regs.get(r))
        assert v is not None, r
        return v

    def address(a, b):  # register + register: the object's delay line and a position in it
        x, y = get(a), get(b)
        if x[0] != 'o':
            x, y = y, x
        assert x[0] == 'o' and y[0] == 'x', (x, y)
        return x[1], y

    def element(a, b):
        k, y = address(a, b)
        name, m, src = y[1], y[2], y[3]
        if m is None:                 # a position used as it is: a field of the object
            bounds.setdefault(src, set()).add(k)
        return k, name, m, src

    for l in lines[loop + 1:end]:
        if l.startswith(('REX_PLAIN_BARRIER', 'REX_FM_OLD', 'cr6.compare<')):
            continue
        l = re.sub(r'^REX_FM_NEW\([^;]*;\) ', '', l)
        if m := re.fullmatch(r'cr6\.compare\((.*)\);', l):
            last_compare = l
            continue
        # --- integers
        if m := re.fullmatch(R + r' = REX_LOAD_U(32|64)\(sp\.u32 \+ (\d+)\);', l):
            ints[int(m[1])] = slot[int(m[3])]
        elif m := re.fullmatch(r'REX_STORE_U(32|64)\(sp\.u32 \+ (\d+), r(\d+)\.u\1\);', l):
            slot[int(m[2])] = get(int(m[3]))
        elif m := re.fullmatch(R + r' = REX_LOAD_U32\(r(\d+)\.u32 \+ (-?\d+)\);', l):
            b = get(int(m[2]))
            assert b[0] == 'o', l
            off = b[1] + int(m[3])
            ints[int(m[1])] = ('v', new('uint32_t', field(off, 'i', False)), off)
        elif m := re.fullmatch(R + r' = \(\(uint32_t\)\(r(\d+)\.u32 << 2\)\);', l):
            v = get(int(m[2]))
            assert v[0] == 'v' and v[2] is not None, l
            ints[int(m[1])] = ('x', v[1], None, v[2])
        elif m := re.fullmatch(R + r' = \(\(uint32_t\)\(r(\d+)\.u32 << 2\) & (0x[0-9A-F]+)u\);', l):
            v = get(int(m[2]))
            assert v[0] == 'v' and int(m[3], 16) & 3 == 0, l
            ints[int(m[1])] = ('x', v[1], int(m[3], 16) >> 2, None)
        elif m := re.fullmatch(R + r' = ' + R + r' - ' + R + ';', l):
            a, b = get(int(m[2])), get(int(m[3]))
            assert a[0] == b[0] == 'v', l
            ints[int(m[1])] = ('v', new('uint32_t', '%s - %s' % (a[1], b[1])), None)
        elif m := re.fullmatch(R + r' = ' + R + r' \+ (-?\d+);', l):
            v = get(int(m[2]))
            if v[0] == 'v':
                ints[int(m[1])] = ('v', new('uint32_t', '%s + %su' % (v[1], m[3])), v[2])
            else:
                ints[int(m[1])] = (v[0], v[1] + int(m[3]))
        elif m := re.fullmatch(R + r' = r(\d+)\.u32 & (0x[0-9A-F]+);', l):
            v = get(int(m[2]))
            assert v[0] == 'v', l
            ints[int(m[1])] = ('v', new('uint32_t', '%s & %s' % (v[1], m[3])), v[2], int(m[3], 16))
        elif m := re.fullmatch(r'REX_STORE_U32(?:_C)?\((?:\d+, )?r(\d+)\.u32 \+ (-?\d+), r(\d+)\.u32\);', l) or \
                re.fullmatch(r'REX_STORE_U32_CB\(\d+, r(\d+)\.u32 \+ (-?\d+), r(\d+)\.u32\);', l):
            b, v = get(int(m[1])), get(int(m[3]))
            assert b[0] == 'o' and v[0] == 'v' and len(v) == 4 and v[2] == b[1] + int(m[2]), l  # position = (position + 1) & mask
            masks[v[2]] = v[3]
            out.append('%s = %s;' % (field(v[2], 'i', True), v[1]))
        elif m := re.fullmatch(r'ea = 4 \+ r(\d+)\.u32;', l):
            v = get(int(m[1]))
            assert v[0][0] == 'P', l
            ea = (v[0], v[1] + 4)
        elif m := re.fullmatch(r'r(\d+)\.u32 = ea;', l):
            ints[int(m[1])] = ea
        # --- singles
        elif m := re.fullmatch(r'(?:f(\d+)\.f64 = double\(REX_LOAD_F32|(temp)\.u32 = REX_LOAD_U32\()\(?(.*?)\)+;', l):
            at = m[3]
            if at == 'ea':
                v = new('float', 'Load(base, %s + %du)' % ea)
            elif q := re.fullmatch(r'r(\d+)\.u32 \+ (-?\d+)', at):
                b = get(int(q[1]))
                if b[0] == 'o':
                    v = new('float', field(b[1] + int(q[2]), 'f', False))
                else:
                    assert b[0][0] == 'P', l
                    v = new('float', 'Load(base, %s + %du)' % (b[0], b[1] + int(q[2])))
            else:
                q = re.fullmatch(r'r(\d+)\.u32 \+ r(\d+)\.u32', at)
                k, name, mask, src = element(int(q[1]), int(q[2]))
                if src is not None and src - k == 8:   # a filter's two last values, one of them chosen
                    v = new('float', '%s ? %s : %s' % (name, field(k + 4, 'f', False), field(k, 'f', False)))
                else:
                    v = new('float', 'Load(o, %du + size_t(%s) * 4)' % (k, name if mask is None else '(%s & %du)' % (name, mask)))
            if m[2]:
                temp = v
            else:
                flt[int(m[1])] = v
        elif m := re.fullmatch(r'f(\d+)\.f64 = double\(temp\.f32\);', l):
            flt[int(m[1])] = temp
        elif m := re.fullmatch(r'temp\.f32 = float\(f(\d+)\.f64\);', l):
            temp = flt[int(m[1])]
        elif m := re.fullmatch(r'f(\d+)\.f64 = double\(float\(f(\d+)\.f64 ([-+*]) f(\d+)\.f64\)\);', l):
            flt[int(m[1])] = new('float', '%s %s %s' % (flt[int(m[2])], m[3], flt[int(m[4])]))
        elif m := re.fullmatch(r'f(\d+)\.f64 = double\(float\(std::fma\(f(\d+)\.f64, f(\d+)\.f64, f(\d+)\.f64\)\)\);', l):
            flt[int(m[1])] = new('float', 'Fused(%s, %s, %s)' % tuple(flt[int(m[i])] for i in (2, 3, 4)))
        elif m := re.fullmatch(r'REX_STORE_U32(?:_CB\(\d+, |_C\(|\()(.*), temp\.u32\);', l):
            at = m[1]
            if at == 'ea':
                out.append('Store(base, %s + %du, %s);' % (ea[0], ea[1], temp))
            elif q := re.fullmatch(r'r(\d+)\.u32 \+ (-?\d+)', at):
                b = get(int(q[1]))
                assert b[0] == 'o', l
                out.append('%s = %s;' % (field(b[1] + int(q[2]), 'f', True), temp))
            else:
                q = re.fullmatch(r'r(\d+)\.u32 \+ r(\d+)\.u32', at)
                k, name, mask, src = element(int(q[1]), int(q[2]))
                assert mask is None and src - k != 8, l
                out.append('Store(o, %du + size_t(%s) * 4, %s);' % (k, name, temp))
        else:
            raise SystemExit('in the loop: ' + l)
    # the end of a sample: the step of the mix (f0 towards the value wanted), as in the game's code
    assert last_compare == 'cr6.compare(f31.f64, f12.f64);' or 'f31' in last_compare, last_compare
    want = ['if (!cr6.gt) goto loc_829CB6EC;', 'f13.f64 = double(REX_LOAD_F32(r31.u32 + 0));', 'cr6.compare(f0.f64, f13.f64);',
            'if (!cr6.lt) goto loc_829CB6EC;', 'f0.f64 = double(float(f0.f64 + f31.f64));', 'loc_829CB6EC:',
            'cr6.compare(f31.f64, f12.f64);', 'if (!cr6.lt) goto loc_829CB700;', 'cr6.compare(f0.f64, f12.f64);',
            'if (!cr6.gt) goto loc_829CB700;', 'f0.f64 = double(float(f0.f64 + f31.f64));', 'loc_829CB700:',
            'r18.u64 = REX_LOAD_U32(sp.u32 + 80);', 'r18.s64 = r18.s64 + 4;', 'REX_STORE_U32(sp.u32 + 80, r18.u32);',
            '--ctr.u64;', 'if (ctr.u32 != 0) goto loc_829CAB78;', 'loc_829CB710:']
    got = [re.sub(r'^REX_FM_NEW\([^;]*;\) ', '', l) for l in tail if not l.startswith('REX_FM_OLD')][:len(want)]
    assert got == want, got
    level = field(0, 'f', False)
    assert 0 not in written
    # what the loop finds at the start of a sample is what it leaves at its end
    for r in set(ints) & set(first_regs):
        used_first = re.search(r'\br%d\b' % r, next((l for l in lines[loop + 1:end] if re.search(r'\br%d\b' % r, l)), ''))
        first = next(l for l in lines[loop + 1:end] if re.search(r'\br%d\b' % r, l))
        if not re.match(r'r%d\.\w+ = (?!.*\br%d\b)' % (r, r), first):
            assert ints[r] == first_regs[r], (r, first, ints[r], first_regs[r])
    steps = {k: v for k, v in slot.items() if k in moving}
    assert steps[572] == ('P572', 4) and steps[580] == ('P580', 4) and steps[80] == ('P80', 0), steps
    # the delay lines and the fields lie apart; a position used as it is stays below its line's length
    lines_at = {}
    for src, ks in bounds.items():
        for k in ks:
            if src - k == 8:
                continue
            assert src in masks, (src, k)
            lines_at[k] = max(lines_at.get(k, 0), masks[src])
    for t in out:
        if m := re.search(r'Load\(o, (\d+)u \+ size_t\(\(v\d+ & (\d+)u\)', t):
            lines_at[int(m[1])] = max(lines_at.get(int(m[1]), 0), int(m[2]))
    for k, mask in lines_at.items():
        for off in fields:
            assert not k <= off < k + 4 * (mask + 1), (k, mask, off)
        for k2, mask2 in lines_at.items():
            assert k2 == k or k2 >= k + 4 * (mask + 1) or k >= k2 + 4 * (mask2 + 1), (k, k2)
    size = max([o + 4 for o in fields] + [k + 4 * (m + 1) for k, m in lines_at.items()])
    limits = sorted((src, masks[src] if src in masks else 1) for src in bounds)
    return dict(out=out, fields=fields, read=read, written=written, size=size, limits=limits, level=level, slot=slot,
                last=flt[1], moving=moving, regs=first_regs)


def code(t):
    names = lambda k: ('F%d' if t['fields'][k] == 'f' else 'I%d') % k
    f = [MARK, 'namespace fnxf_reverb {',
         'inline float Load(const uint8_t* at, size_t off) { uint32_t u; std::memcpy(&u, at + off, 4); u = __builtin_bswap32(u); '
         'float f; std::memcpy(&f, &u, 4); return f; }',
         'inline void Store(uint8_t* at, size_t off, float f) { uint32_t u; std::memcpy(&u, &f, 4); u = __builtin_bswap32(u); '
         'std::memcpy(at + off, &u, 4); }',
         'inline uint32_t LoadI(const uint8_t* at, size_t off) { uint32_t u; std::memcpy(&u, at + off, 4); return __builtin_bswap32(u); }',
         'inline void StoreI(uint8_t* at, size_t off, uint32_t u) { u = __builtin_bswap32(u); std::memcpy(at + off, &u, 4); }',
         'inline float Fused(float a, float b, float c) { return float(std::fma(double(a), double(b), double(c))); }',
         'constexpr uint32_t kSize = %du;  // of the object' % t['size'],
         '// true: the samples are done, the object, the buffers and the stack as the game\'s loop leaves them',
         '__attribute__((noinline, hot)) bool Run(uint8_t* base, uint32_t object, uint32_t sp, uint32_t count, double from, double step, '
         'double zero, float f9, float f10, float f11, double* last) {',
         '\tuint32_t P80 = LoadI(base, sp + 80u), P572 = LoadI(base, sp + 572u), P580 = LoadI(base, sp + 580u);',
         '\tconst float f31 = float(step), f12 = float(zero);',
         '\tfloat f0 = float(from);',
         '\tif (double(f0) != from || double(f31) != step || double(f12) != zero || !count || count > 65536u) return false;',
         '\t// apart, and none past the end of the guest\'s memory',
         '\tconst uint64_t length = uint64_t(count) * 4 + 8, at = object, stack = sp;',
         '\tif (at + kSize > 0xE0000000ull || stack + 700 > 0xE0000000ull || (stack < at + kSize && at < stack + 700)) return false;',
         '\tfor (const uint64_t p : {uint64_t(P80), uint64_t(P572), uint64_t(P580)})',
         '\t\tif (p < 4096 || p + length > 0xE0000000ull || (p < at + kSize && at < p + length) || (p < stack + 700 && stack < p + length)) return false;',
         '\tuint8_t* const __restrict o = base + object;']
    for off in sorted(t['fields']):
        kind = t['fields'][off]
        f.append('\t%s%s %s = %s(o, %du);' % ('' if off in t['written'] else 'const ', 'float' if kind == 'f' else 'uint32_t', names(off),
                                            'Load' if kind == 'f' else 'LoadI', off))
    f.append('\tif (%s) return false;' % ' || '.join('I%d > %du' % x for x in t['limits']))
    f.append('\tfloat f1 = 0.0f;')
    f.append('\tfor (uint32_t left = count; left; --left) {')
    f += ['\t\t' + l for l in t['out']]
    f += ['\t\tf1 = %s;' % t['last'],
          '\t\tif (f31 > f12 && f0 < %s) f0 = f0 + f31;' % t['level'],
          '\t\tif (f31 < f12 && f0 > f12) f0 = f0 + f31;',
          '\t\tP80 += 4u; P572 += 4u; P580 += 4u;', '\t}']
    for off in sorted(t['written']):
        f.append('\t%s(o, %du, %s);' % ('Store' if t['fields'][off] == 'f' else 'StoreI', off, names(off)))
    f += ['\tStoreI(base, sp + 80u, P80); StoreI(base, sp + 572u, P572); StoreI(base, sp + 580u, P580);']
    for k in (84, 312, 320, 328):   # what the game's loop parks on its stack
        v = t['slot'][k]
        assert v[0] == 'o'
        f.append('\t%s(base, sp + %du, object + %du);' % ('StoreI' if k == 84 else 'StoreW', k, v[1]))
    f += ['\t(void)LoadI;',
          '\tfor (uint32_t p = object >> 12, e = (object + kSize - 1) >> 12; p <= e; ++p) REX_CARD(p << 12);',
          '\tfor (uint32_t p = (P580 + 4u - count * 4u) >> 12, e = P580 >> 12; p <= e; ++p) REX_CARD(p << 12);',
          '\t*last = double(f1);', '\treturn true;', '}', '}  // namespace fnxf_reverb',
          'extern "C" bool g_fnxf_xiii_fast_reverb;', '']
    text = '\n'.join(f)
    return text.replace('inline float Fused', 'inline void StoreW(uint8_t* at, size_t off, uint64_t u) { u = __builtin_bswap64(u); '
                        'std::memcpy(at + off, &u, 8); }\ninline float Fused', 1).replace('\t(void)LoadI;\n', '')


def main():
    files = sys.argv[1:] or glob.glob(os.path.join(ROOT, 'app', 'generated', 'default', '*_recomp.*.cpp'))
    for path in files:
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        if FUNC + '(' not in text or not (span := split(text)):
            continue
        if MARK in text:
            print(os.path.basename(path), 'already done')
            return
        crlf = '\r\n' in text
        body = text[span[0]:span[1]].replace('\r\n', '\n')
        t = translate(body)
        label = 'loc_829CAB78:\n'
        assert body.count(label) == 1
        call = ('\tif (g_fnxf_xiii_fast_reverb && fnxf_reverb::Run(base, r31.u32, sp.u32, ctr.u32, f0.f64, f31.f64, f12.f64, float(f9.f64), '
                'float(f10.f64), float(f11.f64), &f1.f64)) goto loc_829CB710;  ' + MARK + '\n')
        new = code(t) + body.replace(label, call + label)
        if crlf:
            new = new.replace('\n', '\r\n')
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(text[:span[0]] + new + text[span[1]:])
        print('%s: %d operations, %d fields (%d written), %d positions, object %d bytes' % (
            os.path.basename(path), len(t['out']), len(t['fields']), len(t['written']), len(t['limits']), t['size']))
        return
    raise SystemExit(FUNC + ' not found')


main()
