#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-31): the game's stack pointer handed from function to function in a register (a post-codegen pass,
run after stack_pointer.py).

Every function of the game takes its frame by writing ctx.r1 and gives it back by writing it again, and what it calls reads it:
two stores and one or two loads a call, 2 % of the main thread's time in a fight (profile of version 34). Here a function called
directly (`__fast_sub_X`) gets it as one more argument, `p_sp`, and keeps it in a local: ctx.r1 is written only when somebody
reads it there.

Who reads ctx.r1: a call through a pointer, the system, the app's own functions, a trap, a function this pass leaves alone.
Before each of them, REX_SP_OUT() unless ctx.r1 holds it already. A function called through a pointer or by the app
(DEFINE_REX_FUNC) must also leave ctx.r1 as it found it: it is written back before a return where something may have changed it.
Three facts are followed along every path: ctx.r1 is this function's stack pointer now (S), ctx.r1 is what it was at the start (E),
neither. Which functions give r1 back is stack_pointer.py's proof; one that is not proven, or whose text this pass does not
know, stays as it was, and a caller of the new kind treats it like the app's.

Switch: -DREX_SP_ARGS_OFF (the argument is there and nobody uses it: ctx.r1 written each time). What is handed to a call out of the
game's code, r1 included, is compared by tools/args_difftest.

  python tools/sp_args.py --gen app/generated/default [--restore]
"""
import argparse
import collections
import concurrent.futures
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import ro_loads  # noqa: E402
import stack_pointer as sp  # noqa: E402

MARK = '// sp_args.py: '
MACROS = MARK + '''the guest stack pointer as an argument of the direct calls (-DREX_SP_ARGS_OFF: ctx.r1 written each time)
#if defined(REX_SP_ARGS_OFF) || defined(REX_STACK_POINTER_OFF)
#define REX_SPA_ARG() [[maybe_unused]] PPCRegister& sp = ctx.r1
#define REX_SPA_CTX() [[maybe_unused]] PPCRegister& sp = ctx.r1
#define REX_SPA_OUT() ((void)0)
#define REX_SPA_IN() ((void)0)
#else
#define REX_SPA_ARG() PPCRegister sp; sp.u64 = p_sp
#define REX_SPA_CTX() PPCRegister sp = ctx.r1
#define REX_SPA_OUT() (ctx.r1.u64 = sp.u64)
#define REX_SPA_IN() (sp.u64 = ctx.r1.u64)
#endif
// sp_args.py end
'''
HEAD = re.compile(r'^(?:DEFINE_REX_FUNC\((\w+)\)|extern "C" \w+ (__fast_\w+)\((PPCContext& __restrict ctx, uint8_t\* base.*)\)) \{$')
PROTO = re.compile(r'^(extern "C" \w+ )(__fast_\w+)\((PPCContext& __restrict ctx, uint8_t\* base[^()]*)\)( \{|;)$')
FAST = re.compile(r'(?<!\w)(__fast_\w+)\((ctx, base[^()]*)\)')
NAMED = re.compile(r'(?<!\w)(__fast_\w+)\b(?!\()')
ADDED = re.compile(r' ?REX_SPA_(?:ARG|CTX|OUT|IN)\(\);')
USES = re.compile(r'(?<![\w.])(?:ctx\.r1|sp)(?=\.)')
WRITE = re.compile(r'(?<![\w.])(?:ctx\.r1|sp)\.\w+ (?:[-+*/|&^%]|<<|>>)?=(?!=)')
WHOLE = re.compile(r'(?<![\w.])ctx\.r1(?![\w.])|setjmp|longjmp')
RETURN = re.compile(r'(?<!\w)return\b')
IFRET = re.compile(r'^(\s*if \(.*\)) (return\b[^;]*;)(.*)$')
FRONT = re.compile(r'^\t(?:REX_(?:VL_OUT|VL_IN|FM_NEW|FM_OLD)\((?:[^()]|\([^()]*\))*\);? ?)+(goto \w+;|return\b.*)$')


def strip(line):
    return sp.ADDED.sub('', line)


def bodies(lines):
    i = 0
    while i < len(lines):
        m = HEAD.match(lines[i]) if lines[i][:1] in ('D', 'e') else None
        if m:
            j = i + 1
            while lines[j] != '}':
                j += 1
            yield m[1] or m[2], i, j
            i = j
        i += 1


def outside(s, hooked):
    """The calls of a statement: (the fast ones, True when it also calls something else that is handed ctx)."""
    fast = [m[0] for m in FAST.findall(s)]
    rest = FAST.sub('', s)
    return fast, bool(re.search(r'\(ctx[,)]|REX_CALL_INDIRECT|\bctx, base\b|&ctx\b', rest))


def scan(path):
    """{name: (r1 used, fast callees, calls out, known)} and the fast functions named other than in a call."""
    lines = sp.read(path).split('\n')
    out, named = {}, set()
    for name, i, j in bodies(lines):
        used = known = None
        fast, other = set(), False
        known = lines[i + 1].startswith('\tREX_FUNC_PROLOGUE();')
        for k in range(i + 1, j):
            l = lines[k]
            t = l.lstrip()
            if t.startswith('//'):
                continue
            l = strip(l)
            if WHOLE.search(l):
                known = False
            r1 = USES.search(l)
            used = used or bool(r1)
            if 'ctx' in l or 'REX_CALL_INDIRECT' in l:  # (the macro names ctx itself)
                f, o = outside(l, None)
                fast.update(f)
                other |= o
                if (f or o) and (r1 or len(f) + o > 1) or (f or o) and re.match(r'if \(', t) and f:
                    known = False
                named.update(NAMED.findall(l))
        if ro_loads.blocks_of({k: FRONT.sub(r'\t\1', lines[k]) for k in range(i + 1, j)}, i + 1, j) is None:
            known = False
        out[name] = (bool(used), fast, other, known)
    return out, named


def classes(info, good, pointed):
    """new: gets p_sp; silent: neither reads ctx.r1 nor changes it, nor what it calls; mod: may leave ctx.r1 changed."""
    fast = {n for n in info if n.startswith('__fast_')}
    ok = {n for n in fast if info[n][3] and good.get(n[7:], False) and n not in pointed}
    callers = collections.defaultdict(set)
    for n, x in info.items():
        for c in x[1]:
            callers[c].add(n)
    # greatest fixed point: no use of r1, no call out, only silent callees
    silent = {n for n in fast if not info[n][0] and not info[n][2]}
    work = [n for n in fast if n not in silent]
    while work:
        for c in callers[work.pop()]:
            if c in silent:
                silent.discard(c)
                work.append(c)
    new = ok - silent
    mod = {n for n in new if info[n][2] or any(c not in new and c not in silent for c in info[n][1])}
    work = list(mod)
    while work:
        for c in callers[work.pop()]:
            if c in new and c not in mod:
                mod.add(c)
                work.append(c)
    return new, silent, mod


def rewrite(lines, name, i, j, new, silent, mod, good, hooked, stats):
    fast = name.startswith('__fast_')
    body = [strip(lines[k]) if not lines[k].lstrip().startswith('//') else lines[k] for k in range(i + 1, j)]
    text = {k: body[k - i - 1] for k in range(i + 1, j)}
    flow = ro_loads.blocks_of({k: FRONT.sub(r'\t\1', text[k]) for k in text}, i + 1, j)

    def kind(s):
        """'', 'new', 'mod', 'silent', 'kept' (a call that reads ctx.r1 and gives it back), 'out' (one not proven to)."""
        if 'ctx' not in s and 'REX_CALL_INDIRECT' not in s:
            return ''
        f, other = outside(s, None)
        if f:
            n = f[0]
            return 'mod' if n in mod else 'new' if n in new else 'silent' if n in silent else 'kept' if good.get(n[7:], False) else 'out'
        if not other:
            return ''
        calls = sp.CALL.findall(s)
        return 'kept' if calls and 'REX_CALL_INDIRECT' not in s and all(good.get(n, False) and (p or n not in hooked) for p, n in calls) else 'out'

    def run(block, st, edits=None):
        # st: (S, E)
        for k, s, nested in block:
            a = st
            c = kind(s)
            if c in ('kept', 'out'):
                if edits is not None and not a[0]:
                    edits[k, 'before'] = True
                a = (True, a[1] and a[0]) if a[0] else (True, False)
                if c == 'out':
                    if edits is not None:
                        edits[k, 'after'] = True
                    a = (True, False)
            elif c == 'mod':
                a = (False, False)
            if WRITE.search(s):
                a = (False, a[1])
            if RETURN.search(s) and not fast and not (a[0] or a[1]):
                if edits is not None:
                    edits[k, 'return'] = True
            st = (st[0] and a[0], st[1] and a[1]) if nested else a
        return st

    class St(tuple):
        def copy(self):
            return St(self)
    ins = ro_loads.forward(flow, St((not fast, not fast)), lambda b, st: St(run(b, st)), lambda a, b: St((a[0] and b[0], a[1] and b[1])))
    edits = {}
    end = None
    for b, (block, st) in enumerate(zip(flow[0], ins)):
        if st is ro_loads.TOP:
            continue
        o = run(block, st, edits)
        if b == len(flow[0]) - 1:
            end = o
    for k in text:
        l = text[k]
        if l.lstrip().startswith('//'):
            continue
        l = sp.R1.sub('sp', l)
        l = FAST.sub(lambda m: '%s(%s, sp.u64)' % (m[1], m[2]) if m[1] in new else m[0], l)
        if (k, 'return') in edits:
            m = IFRET.match(l)
            if m:
                l = '%s { REX_SPA_OUT(); %s }%s' % (m[1], m[2], m[3])
            else:
                l = re.sub(r'(?<!\w)return\b', 'REX_SPA_OUT(); return', l, count=1)
            stats['written back before a return'] += 1
        if (k, 'before') in edits:
            t = l.lstrip()
            assert not (t.startswith('if (') and kind(t) == ''), l
            l = l[:len(l) - len(t)] + 'REX_SPA_OUT(); ' + t
            stats['written before a call'] += 1
        if (k, 'after') in edits:
            l += ' REX_SPA_IN();'
            stats['read again'] += 1
        text[k] = l
    if end is not None and not fast and not (end[0] or end[1]) and not RETURN.search(text[j - 1]):
        text[j - 1] += ' REX_SPA_OUT();'
        stats['written back before a return'] += 1
    text[i + 1] += ' REX_SPA_ARG();' if fast else ' REX_SPA_CTX();'
    for k, l in text.items():
        lines[k] = l
    stats['functions'] += 1
    stats['frames'] += sum(1 for l in body if WRITE.search(l) and not l.lstrip().startswith('//'))


def one(job):
    path, new, silent, mod, good, hooked, known, back = job
    old = sp.read(path)
    stats = collections.Counter()
    lines = old.split('\n')
    if path.endswith('.cpp') and '_recomp' in path:
        for name, i, j in list(bodies(lines)):
            f = known[name]
            if name in new or not name.startswith('__fast_') and f[3] and good.get(name, False) and (f[0] or any(c in new for c in f[1])):
                rewrite(lines, name, i, j, new, silent, mod, good, hooked, stats)
            elif any(c in new for c in f[1]):  # a text this pass does not know: ctx.r1 before and after
                stats['left, calling the new kind'] += 1
                for k in range(i + 1, j):
                    l = lines[k]
                    m = FAST.search(l)
                    if m and m[1] in new and not l.lstrip().startswith('//'):
                        t = l.lstrip()
                        x = re.match(r'^((?:[\w.]+ = )?)(__fast_\w+)\((ctx, base[^()]*)\);(.*)$', t)
                        if not x:
                            raise SystemExit('sp_args: a call of a form this pass does not know: ' + l)
                        lines[k] = l[:len(l) - len(t)] + '{ const uint64_t spa_kept = ctx.r1.u64; %s%s(%s, ctx.r1.u64); ctx.r1.u64 = spa_kept; }%s' % (x[1], x[2], x[3], x[4])
    for k, l in enumerate(lines):
        if l.startswith('extern "C"'):
            m = PROTO.match(l)
            if m and m[2] in new:
                lines[k] = '%s%s(%s, uint64_t p_sp)%s' % (m[1], m[2], m[3], m[4])
    text = '\n'.join(lines)
    if text != old:
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(text)
    return stats


def restore(path):
    old = sp.read(path)
    if 'p_sp' not in old and 'REX_SPA_' not in old and 'spa_kept' not in old:
        return 0
    text = re.sub(r'\{ const uint64_t spa_kept = ctx\.r1\.u64; (.*?), ctx\.r1\.u64\); ctx\.r1\.u64 = spa_kept; \}', r'\1);', old)
    text = text.replace(', uint64_t p_sp)', ')')
    text = re.sub(r'^(\s*if \(.*\)) \{ REX_SPA_OUT\(\); (return\b[^;]*;) \}', r'\1 \2', text, flags=re.M)
    text = re.sub(r'REX_SPA_OUT\(\); (?=\S)', '', text)
    text = ADDED.sub('', text)
    text = FAST.sub(lambda m: m[0].replace(', sp.u64)', ')'), text)
    lines = text.split('\n')
    was = old.split('\n')
    for _, i, j in bodies(was):
        if 'REX_SPA_' in was[i + 1]:
            for k in range(i + 1, j):
                if not lines[k].lstrip().startswith('//'):
                    lines[k] = re.sub(r'(?<![\w.])sp(?=\.(?:u|s)\d)', 'ctx.r1', lines[k])
    with open(path, 'w', encoding='utf-8', newline='') as f:
        f.write('\n'.join(lines))
    return 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, 'fnxf_xiii_recomp.*.cpp')))
    headers = sorted(glob.glob(os.path.join(a.gen, 'fnxf_xiii_funcs*.h')))
    pch = os.path.join(a.gen, 'fnxf_xiii_pch.h')
    text = sp.read(pch)
    with concurrent.futures.ProcessPoolExecutor(min(8, os.cpu_count() or 4)) as pool:
        if a.restore:
            n = sum(pool.map(restore, files + headers, chunksize=4))
            clean = re.sub(r'\n' + re.escape(MARK) + r'.*?// sp_args\.py end\n', '', text, flags=re.S)
            if clean != text:
                with open(pch, 'w', encoding='utf-8', newline='') as f:
                    f.write(clean)
            print('sp_args: taken out of %d files' % n)
            return
        if MARK in text:
            raise SystemExit('sp_args: the tree has had this pass: --restore first')
        import direct_calls
        hooked = set(direct_calls.hooked())
        info, pointed = {}, set()
        for x, p in pool.map(scan, files, chunksize=4):
            info.update(x)
            pointed |= p
        good = sp_proof(files, pool)
        new, silent, mod = classes(info, good, pointed)
        stats = collections.Counter()
        for s in pool.map(one, [(f, new, silent, mod, good, hooked, info, False) for f in files + headers], chunksize=4):
            stats += s
    with open(pch, 'w', encoding='utf-8', newline='') as f:
        f.write(text + '\n' + MACROS)
    print('sp_args: %d functions called directly: %d get the stack pointer, %d never need it, %d leave ctx.r1 changed; %s' % (
        sum(n.startswith('__fast_') for n in info), len(new), len(silent), len(mod), ', '.join('%d %s' % (v, k) for k, v in stats.items())))


def summaries(path):
    lines = [strip(l) if not l.lstrip().startswith('//') else l for l in sp.read(path).split('\n')]
    out = {}
    for name, lo, hi in sp.functions(lines):
        for k in range(lo, hi):
            lines[k] = re.sub(r'(?<![\w.])sp(?=\.(?:u|s)\d)', 'ctx.r1', lines[k])
        out.setdefault(name, []).append(sp.summary(lines, lo, hi))
    return out


def sp_proof(files, pool):
    class P:  # stack_pointer.proof with the text of a tree that has had its rewriting
        @staticmethod
        def map(_, fs):
            return pool.map(summaries, fs, chunksize=4)
    return sp.proof(files, P)


if __name__ == '__main__':
    main()
