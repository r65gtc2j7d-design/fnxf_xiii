#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): fewer switches between the two float modes (`msr fpcr`), with the same results.

The 360's vector unit flushes denormals and its FPU does not, so the generator switches the host's mode at every passage from
one to the other: in this game's fights 330 million `msr fpcr` in the recorded run, ~20 cycles each on the Cortex-A57 (4.3 % of
the main thread's time), and five tests of the current mode for each. Most of the instructions behind them give the same bits
in either mode. This pass takes the generator's switches out (kept as comments), and puts back the ones that are needed:

  neutral     moves, sign operations, a constant, an integer converted to float or the reverse, a comparison or fsel of values
              that cannot be denormal doubles, the rounding or the store of a value that cannot be tiny, sqrt of a single,
              the vector estimates (integer tables), lane moves and integer conversions: no mode asked for.
  vector      the vector unit's arithmetic and comparisons: flush on.
  scalar      single loads and stores, single arithmetic, everything else of the FPU: flush off, or, for the statements
              float_modes_sites.txt names (tools/float_modes_sites.py: where the recorded run says a switch costs more), the
              forms of sdk/include/rex/ppc/diet_ops.h that give the flush-off result in either mode (one test, the rare case
              computed apart with the mode cleared).

What a register can hold is a forward must data flow over the function (S: the value of a single; P: not a denormal double;
Z: zero, infinity, NaN or at least 2^-126 in size), and so is the mode: on, off or unknown (at the entry, after a call, where two
paths disagree). A switch is written where a statement needs a mode that is not proven current: unconditional when the other
one is, with the generator's test when it is unknown, as every function always did for its caller's mode.

The rounding: vector code rounds to nearest, scalar code as the guest asks, so the forms above may only run in the other mode
while the guest asks for nearest. It asks for anything else in one place, between two calls of the C library's _ctrlfp
(sub_82973610, toward zero, restored before it returns): the functions that write the FPSCR and all they call are left as
generated (RN_WRITERS), and so is every function in which a statement is not one of the known forms.

  python tools/float_modes.py --gen app/generated/default [--restore]
"""
import argparse
import concurrent.futures
import glob
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ro_loads import START, TOP, blocks_of, forward  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
SITES = os.path.join(HERE, 'float_modes_sites.txt')
ON, OFF = 'on', 'off'
S, P, Z = 1, 2, 4  # facts about a register's double
SWITCH = re.compile(r'^ctx\.fpscr\.(en|dis)ableFlushMode(Unconditional)?\(\);$')
OURS = re.compile(r'(?<=\t)ctx\.fpscr\.(?:en|dis)ableFlushMode(?:Unconditional)?\(\); (?=\S)')
TEXT = {(ON, True): 'ctx.fpscr.enableFlushModeUnconditional();', (ON, False): 'ctx.fpscr.enableFlushMode();',
        (OFF, True): 'ctx.fpscr.disableFlushModeUnconditional();', (OFF, False): 'ctx.fpscr.disableFlushMode();'}
F = r'((?:ctx\.)?f\d+)'
V = r'(?:ctx\.)?v(?:\d+|Temp)'
KILL = re.compile(r'\(ctx, base|REX_CALL_INDIRECT|ppc_setjmp|ppc_longjmp|ctx\.fpscr|\(ctx\)')
FLOAT = re.compile(r'\.f64|\.f32|_ps\(|_ps1|float|double|sqrt|fma|isgreater|isless|isnan|isunord|vmx_|fcti|cvt|_pd\(')
TOUCH = re.compile(r'^REX_TASK_TOUCH\((?:[^()]|\([^()]*\))*\); ')
MOVE = re.compile(r'^%s\.f64 = %s\.f64;$' % (F, F))
PARAM = re.compile(r'^%s\.f64 = p_f\d+;$' % F)
RETURN = re.compile(r'^return %s\.f64;$' % F)
CONST = re.compile(r'^%s\.f64 = double\(REX_RO_F32\((?:ctx\.)?r\d+\.u32 \+ -?\d+, 0x\w+, 0x(\w{8})u\)\);$' % F)
LFS = re.compile(r'^%s\.f64 = double\(REX_LOAD_F32\(((?:[^()]|\([^()]*\))*)\)\);$' % F)
LFST = re.compile(r'^%s\.f64 = double\(((?:ctx\.)?temp)\.f32\);$' % F)
STFS = re.compile(r'^((?:ctx\.)?temp)\.f32 = float\(%s\.f64\);$' % F)
FRSP = re.compile(r'^%s\.f64 = double\(float\(%s\.f64\)\);$' % (F, F))
CONST2 = re.compile(r'^%s\.u64 = REX_RO_U64\((?:ctx\.)?r\d+\.u32 \+ -?\d+, 0x\w+, 0x(\w{16})ull\);$' % F)
SINGLE2 = re.compile(r'^%s\.f64 = double\(float\(%s\.f64 ([-+*/]) %s\.f64\)\);$' % (F, F, F))
SINGLE3 = re.compile(r'^%s\.f64 = double\(float\((std::fma|rex::ppc::fnmsub|rex::ppc::fnmadd)\(%s\.f64, %s\.f64, (-?)%s\.f64\)\)\);$'
                     % (F, F, F, F))
SQRTS = re.compile(r'^%s\.f64 = double\(float\(sqrt\(%s\.f64\)\)\);$' % (F, F))
FCFID = re.compile(r'^%s\.f64 = double\(%s\.s64\);$' % (F, F))
FCTI = re.compile(r'^%s\.s64 = rex::ppc::fcti[wd]z\(%s\.f64\);$' % (F, F))
CMP = re.compile(r'^((?:ctx\.)?cr\d)\.compare\(%s\.f64, %s\.f64\);$' % (F, F))
FSEL = re.compile(r'^%s\.f64 = __builtin_isgreaterequal\(%s\.f64, 0\.0\) \? %s\.f64 : %s\.f64;$' % (F, F, F, F))
DOUBLE2 = re.compile(r'^%s\.f64 = %s\.f64 ([-+*/]) %s\.f64;$' % (F, F, F))
SIGN = re.compile(r'^%s\.u64 = %s\.u64 (?:\^ |& ~|\| )0x8000000000000000(?:ull)?;$' % (F, F))
WRITES = re.compile(r'(?<![\w.])%s\.\w+ = ' % F)
LOADV = r'simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?%s\.\w+\)' % V
STOREV = r'^simde_mm_store_(?:ps|si128)\((?:\(simde__m128i\*\))?%s\.\w+, ' % V
NEUTRALV = re.compile('|'.join((
    STOREV + r'simde_mm_blend_ps\(%s, simde_mm_permute_ps\(%s, \w+\), \w+\)\);$' % (LOADV, LOADV),
    STOREV + r'simde_mm_(?:permute|blend)_ps\(%s(?:, %s)?, \w+\)\);$' % (LOADV, LOADV),
    STOREV + r'(?:rex::ppc::simde_mm_vct[su]xs|simde_mm_cvtepi32_ps|rex::ppc::vmx_(?:re|rsqrte)(?:_splat)?_ps)\(%s\)\);$' % LOADV,
    # vcfsx with a scale: an integer times 2^-n, n < 32 (the constant 0x3F800000 - (n << 23)): 0, or at least 2^-31
    STOREV + r'simde_mm_mul_ps\(simde_mm_cvtepi32_ps\(%s\), simde_mm_castsi128_ps\(simde_mm_set1_epi32\(int\(0x3[0-9A-F]{2}00000\)\)\)\)\);$'
    % LOADV,
    STOREV + r'REX_CVT_SCALED\(%s, \d+\)\);$' % LOADV,
    r'^(?:ctx\.)?cr\d\.setFromMask\(%s, 0x\w+\);$' % LOADV,
    r'^(?:ctx\.)?(?:temp\.f32|vTemp\.f32\[\d\]|v\d+\.f32\[\d\]) = \d+\.0f;$',
)))
CASTS = re.compile(r'simde_mm_(?:castsi128_ps|castps_si128|blendv_ps|load_ps|store_ps|loadu_ps|storeu_ps|and_ps|or_ps|xor_ps|andnot_ps|cvtepi16_epi32)\b')
# what a statement asks for: (class, cost of the any-mode form in cycles, its text)
NEUTRAL = ('n', 0, None)
ARITH = {'+': 'ADD', '-': 'SUB', '*': 'MUL', '/': 'DIV'}


def strip(s):
    m = TOUCH.match(s)
    return (m[0], s[m.end():]) if m else ('', s)


def scalar(s, st):
    """(need, {register: facts}) of a scalar statement of a known form, else None."""
    g = lambda r: st.get(r, 0)  # noqa: E731
    dbl = lambda r: g(r) & (S | P | Z)  # noqa: E731  not a denormal double
    if (m := MOVE.match(s)):
        return NEUTRAL, {m[1]: g(m[2])}
    if (m := PARAM.match(s)):
        return NEUTRAL, {m[1]: 0}
    if RETURN.match(s):
        return NEUTRAL, {}
    if (m := CONST.match(s)):
        v = int(m[2], 16) & 0x7FFFFFFF
        return (NEUTRAL, {m[1]: S | P | Z}) if v == 0 or v >= 0x00800000 else (('x', 0, None), {m[1]: S | P})
    if (m := CONST2.match(s)):
        v = struct.unpack('>d', bytes.fromhex(m[2]))[0]
        big = v == 0 or v != v or abs(v) >= 2.0 ** -126
        return NEUTRAL, {m[1]: P * (v == 0 or v != v or abs(v) >= 2.0 ** -1022) | Z * big | S * (big and abs(v) < 2.0 ** 128 and
                                                                                             struct.unpack('f', struct.pack('f', v))[0] == v)}
    if (m := LFS.match(s)):
        return ('f', 2, '%s.f64 = REX_FM_LFS(%s);' % (m[1], m[2])), {m[1]: S | P}
    if (m := LFST.match(s)):
        return ('f', 1.5, '%s.f64 = REX_FM_WIDEN(%s);' % (m[1], m[2])), {m[1]: S | P}
    if (m := STFS.match(s)):
        k = g(m[2])
        return NEUTRAL if k & Z else ('f', 2 if k else 2.5, '%s.f32 = REX_FM_%s(%s.f64);' % (m[1], 'STFS' if k else 'STFS_ANY', m[2])), {}
    if (m := FRSP.match(s)):
        k = g(m[2])
        if k & Z:  # too large to round to a tiny one
            return NEUTRAL, {m[1]: S | P | Z}
        if k & S:  # a single already: a move
            return ('f', 0, '%s.f64 = REX_FM_SAME(%s.f64);' % (m[1], m[2])), {m[1]: S | P}
        return ('f', 2 if k else 4, '%s.f64 = REX_FM_%s(%s.f64);' % (m[1], 'ROUND' if k else 'FRSP', m[2])), {m[1]: S | P}
    if (m := SINGLE2.match(s)):
        if g(m[2]) & S and g(m[4]) & S:
            return ('f', 2, '%s.f64 = REX_FM_ROUND(%s.f64 %s %s.f64);' % m.groups()), {m[1]: S | P}
        return ('f', 7, '%s.f64 = REX_FM_%s(%s.f64, %s.f64);' % (m[1], ARITH[m[3]], m[2], m[4])), {m[1]: S | P}
    if (m := SINGLE3.match(s)):
        if g(m[3]) & S and g(m[4]) & S and g(m[6]) & S:
            return ('f', 2, '%s.f64 = REX_FM_ROUND(%s(%s.f64, %s.f64, %s%s.f64));' % m.groups()), {m[1]: S | P}
        return ('x', 0, None), {m[1]: S | P}
    if (m := SQRTS.match(s)):
        return (NEUTRAL, {m[1]: S | P | Z}) if g(m[2]) & (S | Z) else (('x', 0, None), {m[1]: S | P})
    if (m := FCFID.match(s)):
        return NEUTRAL, {m[1]: P | Z}
    if (m := FCTI.match(s)):
        return NEUTRAL, {m[1]: 0}
    if (m := CMP.match(s)):
        n = (not dbl(m[2])) + (not dbl(m[3]))
        return (('f', 2 * n, 'REX_FM_COMPARE(%s, %s.f64, %s.f64);' % m.groups()) if n else NEUTRAL), {}
    if (m := FSEL.match(s)):
        k = g(m[3]) & g(m[4])
        return (NEUTRAL if dbl(m[2]) else
                ('f', 2, '%s.f64 = REX_FM_NOT_NEGATIVE(%s.f64) ? %s.f64 : %s.f64;' % m.groups())), {m[1]: k}
    if (m := DOUBLE2.match(s)):
        both = g(m[2]) & g(m[4]) & S  # sums, products and quotients of singles are 0 or at least 2^-298: exact enough
        return (NEUTRAL if both else ('x', 0, None)), {m[1]: P if both else 0}
    if (m := SIGN.match(s)):
        return NEUTRAL, {m[1]: g(m[2])}
    return None


def step(block, st, out=None):
    """The facts after a block; out gets (line, statement, class, cost, text) of what is not neutral, and the kills."""
    st = dict(st)
    for i, s, nested in block:
        pre, s = strip(s)
        if SWITCH.match(s):
            if out is not None:
                out.append((i, s, 'nested' if nested else 'switch', 0, None))
            continue
        kill = 'ppc_trap(' not in s and KILL.search(s)
        r = None if kill else scalar(s, st)
        if r:
            need, new = r
            for x, k in new.items():
                st[x] = k & st.get(x, 0) if nested else k  # nested: it may not run
        else:
            for x in WRITES.findall(s):
                st.pop(x, None)
            if kill:
                st = {k: v for k, v in st.items() if not k.startswith('ctx.')}
                need = ('kill', 0, None)
            elif 'ppc_trap(' in s:  # comes back in the mode it was called in
                need = NEUTRAL
            elif not FLOAT.search(s) or NEUTRALV.match(s) or not FLOAT.search(CASTS.sub('', s).replace('.f32', '')):
                need = NEUTRAL
            else:
                need = ('?', 0, None)  # as the generator had it
        if out is not None and need[0] != 'n':
            out.append((i, s, 'nested' if nested and need[0] != 'kill' else need[0], need[1], pre + need[2] if need[2] else None))
    return st


def meet(x, y):
    return {k: v & y[k] for k, v in x.items() if k in y and v & y[k]}


def events_of(flow):
    """Per block (None: never reached), its events in order: [line, statement, class, cost, text, the generator's mode there].
    The class is on / off (that mode is needed), f (off, or the any-mode text) or kill (a call: the mode is unknown after it).
    None when a statement that needs a mode has none proven in the generator's code, or not the one its form needs, or may not
    run (inside braces)."""
    ins = forward(flow, {}, step, meet)
    raw = []
    for b, st in zip(flow[0], ins):
        e = []
        if st is not TOP:
            step(b, st, e)
        raw.append(e)

    def run(b, st):
        st = st[0]
        for _, s, k, _, _ in b:
            st = (ON if 'enable' in s else OFF) if k == 'switch' else '?' if k == 'kill' else st
        return {0: st}
    modes = forward((raw, flow[1]), {0: '?'}, run, lambda x, y: x if x == y else {0: '?'})
    out = []
    for e, st in zip(raw, modes):
        if st is TOP:
            out.append(None)
            continue
        st, v = st[0], []
        for i, s, k, cost, text in e:
            if k == 'switch':
                st = ON if 'enable' in s else OFF
                continue
            if k == 'kill':
                v.append([i, s, k, 0, None, st])
                st = '?'
                continue
            if st == '?' or k == 'nested' or (k in 'fx' and st != OFF):
                return None
            v.append([i, s, 'f' if k == 'f' else st, cost, text, st])
        out.append(v)
    return out


def body_events(lines, lo, hi):
    """(flow, events) of a function that has switches and may be changed, else None."""
    if not any(SWITCH.match(l.strip()) for l in lines[lo:hi]):
        return None
    flow = blocks_of(lines, lo, hi)
    e = flow and events_of(flow)
    return (flow, e) if e else None


DIRECT = re.compile(r'\b(?:__fast_|__imp__)?(sub_[0-9A-F]{8})\(ctx, base')


def direct_calls_of(path):
    """({function: what it calls directly}, {those that write the FPSCR}) of a file, by address."""
    calls, writes, name = {}, set(), None
    with open(path, encoding='utf-8') as f:
        for l in f:
            if l[0] != '\t':
                m = START.match(l.rstrip('\n'))
                if m:
                    name = re.search(r'(?<=__fast_)\w+|(?<=DEFINE_REX_FUNC\()\w+', l)[0]
            elif '(ctx, base' in l and not l.lstrip().startswith('//'):
                calls.setdefault(name, set()).update(DIRECT.findall(l))
            elif 'ctx.fpscr.write' in l:
                writes.add(name)
    return calls, writes


def left_alone(gen):
    """The functions that may run while the guest rounds otherwise than to nearest: those that write the FPSCR, their
    callers and all these call."""
    calls, writes = {}, set()
    with concurrent.futures.ProcessPoolExecutor(min(6, os.cpu_count() or 1)) as pool:
        for c, w in pool.map(direct_calls_of, sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))), chunksize=4):
            for n, t in c.items():
                calls.setdefault(n, set()).update(t)
            writes |= w
    work, seen = [n for n in calls if calls[n] & writes] + list(writes), set()
    while work:
        n = work.pop()
        if n not in seen:
            seen.add(n)
            work += calls.get(n, ())
    return seen


def sites():
    """{function: (its scalar statements, those in the any-mode form)}."""
    out = {}
    with open(SITES, encoding='utf-8') as f:
        for l in f:
            if not l.startswith('#'):
                name, n, some = l.rstrip('\n').split('\t')
                some = [x.split('-') for x in some.split(',')]
                out[name] = int(n), {k for x in some for k in range(int(x[0]), int(x[-1]) + 1)}
    return out


def plan(ev, succ, blocks):
    """The switches: {line: (mode, unconditional)} before a statement, and the same after one (at the end of a block that falls
    through). ev: per block, (line, on / off / kill) in order, None for a block never reached."""
    n = len(ev)
    first = [e[0][1] if e else None for e in ev]
    last = [e[-1][1] if e else None for e in ev]
    pred = [[] for _ in range(n)]
    for b in range(n):
        if ev[b] is not None:
            for t in succ[b]:
                pred[t].append(b)
    # the mode the next statement that needs one asks for, on every path (kill: none)
    ahead = [TOP] * n
    work = list(range(n))
    while work:
        b = work.pop()
        if ev[b] is None:
            continue
        a = first[b]
        if a is None:
            a = 'kill' if not succ[b] else TOP
            for t in succ[b]:
                if ahead[t] is not TOP:
                    a = ahead[t] if a is TOP or a == ahead[t] else 'kill'
        if a is not TOP and a != ahead[b]:
            ahead[b] = a
            work += pred[b]
    # a switch at the end of these blocks: before a loop or a join that the other paths reach in that mode (never inside braces: one
    # case of a `switch` is not on the way to the next)
    early = {}
    while True:
        ins = [TOP] * n
        ins[0], work = '?', [0]

        def out(b):
            return early.get(b) or ('?' if last[b] == 'kill' else last[b] or ins[b])
        while work:
            b = work.pop()
            o = out(b)
            for t in succ[b]:
                k = o if ins[t] is TOP or ins[t] == o else '?'
                if k != ins[t]:
                    ins[t] = k
                    work.append(t)
        more = {}
        for t in range(n):
            a = ahead[t]
            if a in (ON, OFF) and ins[t] not in (TOP, a) and len(pred[t]) > 1:
                late = [p for p in pred[t] if out(p) != a]
                if len(late) < len(pred[t]) and all(blocks[p] and not blocks[p][-1][2] and all(ahead[x] == a for x in succ[p]) for p in late):
                    more.update((p, a) for p in late)
        if not more:
            break
        early.update(more)
    before, after = {}, {}
    for b in range(n):
        if ev[b] is None:
            continue
        st = ins[b]
        for i, k in ev[b]:
            if k != 'kill' and k != st:
                before[i] = k, st != '?'
            st = '?' if k == 'kill' else k
        a = early.get(b)
        if a and a != st:
            i, s, _ = blocks[b][-1]
            (before if 'goto ' in s else after)[i] = a, st != '?'
    return before, after


def rewrite(lines, lo, hi, listed):
    """The function's new lines {line: text}, how many any-mode forms, and whether the list fits it; None: left as generated."""
    got = body_events(lines, lo, hi)
    if not got:
        return None
    (blocks, succ), ev = got
    total = sum(e[2] == 'f' for v in ev if v for e in v)
    count, some = listed or (total, ())
    fits = count == total
    new, k, needs = {}, 0, []
    for v in ev:
        if v is None:
            needs.append(None)
            continue
        q = []
        for i, s, c, _, text, mode in v:
            if c == 'f':
                if fits and k in some:
                    new[i] = text
                else:
                    q.append((i, OFF))
                k += 1
            else:
                q.append((i, c))
        needs.append(q)
    before, after = plan(needs, succ, blocks)
    forms = len(new)
    for i in range(lo, hi):
        s = lines[i].strip()
        if SWITCH.match(s):
            new[i] = 'REX_FM_OLD(%s)' % s
    for i, k in before.items():
        new[i] = 'REX_FM_NEW(%s) %s' % (TEXT[k], new.get(i, lines[i].strip()))
    for i, k in after.items():
        new[i] = '%s REX_FM_END(%s)' % (new.get(i, lines[i].strip()), TEXT[k])
    return new, forms, fits


NEW = re.compile(r'REX_FM_NEW\(ctx\.fpscr\.\w+\(\);\) ')
END = re.compile(r' REX_FM_END\(ctx\.fpscr\.\w+\(\);\)')
OLD = re.compile(r'REX_FM_OLD\((ctx\.fpscr\.\w+\(\);)\)')
FORM = re.compile(r'^(\t+(?:REX_TASK_TOUCH\((?:[^()]|\([^()]*\))*\); )?)(.*?)REX_FM_(\w+)\((.*)\)( \? [^;]*)?;$')
BACK = {'LFS': 'double(REX_LOAD_F32(%s))', 'WIDEN': 'double(%s.f32)', 'STFS': 'float(%s)', 'STFS_ANY': 'float(%s)', 'ROUND': 'double(float(%s))',
        'FRSP': 'double(float(%s))', 'SAME': 'double(float(%s))', 'NOT_NEGATIVE': '__builtin_isgreaterequal(%s, 0.0)'}
SIGNS = {v: k for k, v in ARITH.items()}


def back(l):
    """A line as it was before the pass."""
    if 'REX_FM_' not in l:
        return l
    l = END.sub('', NEW.sub('', OLD.sub(r'\1', l)))
    m = FORM.match(l)
    if not m:
        return l
    pre, head, kind, args, tail = m.groups()
    if kind == 'COMPARE':
        cr, a, b = args.split(', ')
        s = '%s.compare(%s, %s)' % (cr, a, b)
    elif kind in SIGNS:
        s = 'double(float(%s))' % (' %s ' % SIGNS[kind]).join(args.split(', '))
    else:
        s = BACK[kind] % args
    return pre + head + s + (tail or '') + ';'


def one_file(job):
    path, only_back, listed, left = job
    with open(path, encoding='utf-8', newline='') as f:
        old = f.read()
    lines = [back(l) for l in old.split('\n')]
    n = dict.fromkeys(('changed', 'as generated', 'rounding', 'forms', 'stale', 'before', 'after'), 0)
    if not only_back:
        start = None
        for i, l in enumerate(lines):
            if l.startswith('\t'):
                continue
            if START.match(l):
                start, name = i + 1, re.search(r'__fast_\w+|(?<=DEFINE_REX_FUNC\()\w+', l)[0]
            elif l == '}' and start:
                lo, start = start, None
                there = sum(SWITCH.match(x.strip()) is not None for x in lines[lo:i])
                if not there:
                    continue
                n['before'] += there
                r = None if name.replace('__fast_', '') in left else rewrite(lines, lo, i, listed.get(name))
                if r is None:
                    n['rounding' if name.replace('__fast_', '') in left else 'as generated'] += 1
                    n['after'] += there
                    continue
                n['changed'] += 1
                n['forms'] += r[1]
                n['stale'] += not r[2]
                for k, s in r[0].items():
                    x = lines[k]
                    lines[k] = x[:len(x) - len(x.lstrip())] + s
                    n['after'] += s.count('REX_FM_NEW(') + s.count('REX_FM_END(')
    new = '\n'.join(lines)
    if new != old:
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(new)
    return n


MARKER = '// perf/exact-cpu: the float mode switches the code needs (tools/float_modes.py)'
MACROS = MARKER + '''
#if defined(REX_FLOAT_MODES_OFF)
#define REX_FM_OLD(x) x
#define REX_FM_NEW(x)
#define REX_FM_END(x)
#define REX_FM_LFS(e) double(REX_LOAD_F32(e))
#define REX_FM_WIDEN(t) double((t).f32)
#define REX_FM_STFS(d) float(d)
#define REX_FM_STFS_ANY(d) float(d)
#define REX_FM_ROUND(d) double(float(d))
#define REX_FM_FRSP(d) double(float(d))
#define REX_FM_SAME(d) double(float(d))
#define REX_FM_ADD(a, b) double(float((a) + (b)))
#define REX_FM_SUB(a, b) double(float((a) - (b)))
#define REX_FM_MUL(a, b) double(float((a) * (b)))
#define REX_FM_DIV(a, b) double(float((a) / (b)))
#define REX_FM_COMPARE(cr, a, b) (cr).compare(a, b)
#define REX_FM_NOT_NEGATIVE(a) __builtin_isgreaterequal(a, 0.0)
#else
#define REX_FM_OLD(x)
#define REX_FM_NEW(x) x
#define REX_FM_END(x) x
#define REX_FM_LFS(e) rex::ppc::WidenAnyMode(REX_LOAD_F32(e))
#define REX_FM_WIDEN(t) rex::ppc::WidenAnyMode((t).f32)
#define REX_FM_STFS(d) rex::ppc::NarrowAnyMode(d)
#define REX_FM_STFS_ANY(d) rex::ppc::DoubleToSingleAnyMode(d)
#define REX_FM_ROUND(d) rex::ppc::RoundAnyMode(d)
#define REX_FM_FRSP(d) rex::ppc::RoundToSingleAnyMode(d)
#define REX_FM_SAME(d) (d)
#define REX_FM_ADD(a, b) rex::ppc::AddSingleAnyMode(a, b)
#define REX_FM_SUB(a, b) rex::ppc::SubSingleAnyMode(a, b)
#define REX_FM_MUL(a, b) rex::ppc::MulSingleAnyMode(a, b)
#define REX_FM_DIV(a, b) rex::ppc::DivSingleAnyMode(a, b)
#define REX_FM_COMPARE(cr, a, b) rex::ppc::CompareAnyMode(cr, a, b)
#define REX_FM_NOT_NEGATIVE(a) rex::ppc::GeZeroAnyMode(a)
#endif
// end of float_modes.py
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true', help="put the generator's switches back")
    a = ap.parse_args()
    paths = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')))
    listed, left = ({}, set()) if a.restore else (sites(), left_alone(a.gen))
    total = {}
    with concurrent.futures.ProcessPoolExecutor(min(6, os.cpu_count() or 1)) as pool:
        for n in pool.map(one_file, [(p, a.restore, listed, left) for p in paths], chunksize=4):
            for k, v in n.items():
                total[k] = total.get(k, 0) + v
    if a.restore:
        print('float_modes: as generated')
        return
    pch = glob.glob(os.path.join(a.gen, '*_pch.h'))[0]
    with open(pch, encoding='utf-8', newline='') as f:
        text = f.read()
    k = text.find(MARKER)
    if k < 0:
        text = text.rstrip('\n') + '\n' + MACROS
    else:
        end = '// end of float_modes.py\n'
        text = text[:k] + MACROS + text[text.index(end, k) + len(end):]
    with open(pch, 'w', encoding='utf-8', newline='') as f:
        f.write(text)
    print('float_modes: %(changed)d functions, %(before)d switches -> %(after)d, %(forms)d statements in their any-mode form; left as '
          'generated: %(rounding)d functions that may round otherwise, %(as generated)d others; %(stale)d the list does not fit' % total)


if __name__ == '__main__':
    main()
