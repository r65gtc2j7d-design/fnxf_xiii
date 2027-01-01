#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): the game's stack pointer (r1) in a C++ local, in the functions that call others.

Every access to the game's stack goes through ctx.r1, and any call may have changed it as far as the compiler knows: it is read
again after each one, just before the stack is (about 85,000 calls a fight frame on the main thread, from the recorded profile's
counts). A function of the game gives r1 back as it found it: the calling convention, on which its own code relies to find its
frame after a call. Here:

  REX_SP_LOCAL();   sp = ctx.r1, at the function's start; then `sp` for `ctx.r1` everywhere in it
  REX_SP_OUT();     after each statement that changes it: ctx.r1 is right at all times, for whatever is called and for the app
  REX_SP_KEPT();    after a direct call to a function proven to give r1 back: nothing
  REX_SP_IN();      after any other call (through a pointer, to a function the app replaces, to the system): sp = ctx.r1

The proof, on the statements themselves: along every path of a function, r1 less what it was at the start; 0 at each return. r1 is
changed by `ea = -N + ctx.r1.u32; ctx.r1.u32 = ea;` (N: a number, or a register that holds one), by `ctx.r1.s64 = <r1 or a local copy of
it>.s64 + N;` and, in 72 functions, by reading back the word at the bottom of the frame, where the same function has put r1 when it
took the frame. Anything else is not proven, nor what calls it. Calls: greatest fixed point over the whole program. A call through a
pointer, to the app or to the system counts as giving r1 back, a function of the game as giving r14 to r31 back, and nobody else
writes the bottom word of a frame: that is the calling convention, which the game's own code relies on after every call. A
function whose last instruction is a call has no return there: what it calls never comes back (an exception, a fatal stop).
The upper half of r1 is 0 from the thread's start on (a stack is never at the first or the last bytes of the 4 GB).

Only the functions listed in stack_pointer_sites.txt are rewritten: those where the compiled code gets shorter, weighted by
how often each part ran (tools/stack_pointer_sites.py). The list changes the speed only.
Switches: -DREX_STACK_POINTER_OFF (a reference to ctx.r1: the code as it was), -DREX_STACK_POINTER_CHECK (each kept value compared
with ctx.r1, FnxfXiiiStackPointerLost(function, sp, r1) when they differ, then read again: build_switch.py --mem-sim has it).

  python tools/stack_pointer.py --gen app/generated/default [--restore] [--all] [--proof FILE]
(the author's tools/r1_local.py and r1_preserve.py have the idea, for trees generated without args_in_registers)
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

MARK = '// stack_pointer.py: '
MACROS = MARK + '''the guest stack pointer as a local (-DREX_STACK_POINTER_OFF: a reference to ctx.r1, the code as it was)
#ifdef REX_STACK_POINTER_OFF
#define REX_SP_LOCAL() [[maybe_unused]] PPCRegister& sp = ctx.r1
#define REX_SP_OUT() ((void)0)
#define REX_SP_IN() ((void)0)
#define REX_SP_KEPT() ((void)0)
#else
#define REX_SP_LOCAL() PPCRegister sp = ctx.r1
#define REX_SP_OUT() (ctx.r1.u64 = sp.u64)
#define REX_SP_IN() (sp.u64 = ctx.r1.u64)
#ifdef REX_STACK_POINTER_CHECK
extern "C" void FnxfXiiiStackPointerLost(const char* function, uint64_t sp, uint64_t r1);
#define REX_SP_KEPT() (sp.u64 != ctx.r1.u64 ? (FnxfXiiiStackPointerLost(__func__, sp.u64, ctx.r1.u64), void(sp.u64 = ctx.r1.u64)) : (void)0)
#else
#define REX_SP_KEPT() ((void)0)
#endif
#endif
// stack_pointer.py end
'''
NAME = re.compile(r'^(?:DEFINE_REX_FUNC\((?:__imp__)?(\w+)\)|extern "C" \w+ __fast_(\w+)\()')
CALL = re.compile(r'(?<!\w)(__fast_|__imp__)?([A-Za-z_]\w*)\(ctx, base\b')
OTHER = re.compile(r'REX_CALL_INDIRECT|\(ctx[,)]')
R1 = re.compile(r'(?<![\w.])ctx\.r1(?=\.)')
WRITE = re.compile(r'(?<![\w.])ctx\.r1\.\w+ (?:[-+*/|&^%]|<<|>>)?=(?!=)')
EA = re.compile(r'^ea = (-?\d+) \+ ctx\.r1\.u32;$')
EAR = re.compile(r'^ea = ctx\.r1\.u32 \+ (r\d+)\.u32;$')
BOTTOM = re.compile(r'^(?:REX_TASK_TOUCH\(\w+\); )?REX_STORE_U32\(ea, ctx\.r1\.u32\);$')
BACK = re.compile(r'^ctx\.r1\.u64 = REX_LOAD_U32\(ctx\.r1\.u32 \+ 0\);$')
OVER = re.compile(r'REX_STORE_\w+\(ctx\.r1\.u32 \+ (-?\d+),')
FRONT = re.compile(r'^\t(?:REX_(?:VL_OUT|VL_IN|FM_NEW|FM_OLD)\((?:[^()]|\([^()]*\))*\);? ?)+(goto \w+;|return\b.*)$')
GIVEN = re.compile(r'(?<![\w.])ctx\.(r\d+) = \1;')
AGAIN = re.compile(r'^(r\d+) = ctx\.\1;$')
PROBE = 'sub_82971AD4'
NUMBER = re.compile(r'^(r\d+)\.s64 = (-?\d+);$')
NUMBER_OR = re.compile(r'^(r\d+)\.u64 = (r\d+)\.u64 \| (\d+);$')
TAKE = re.compile(r'^ctx\.r1\.u32 = ea;$')
GIVE = re.compile(r'^ctx\.r1\.s64 = (ctx\.r1|r\d+)\.s64 \+ (-?\d+);$')
COPY = re.compile(r'^(r\d+)\.(?:u64 = ctx\.r1\.u64|s64 = ctx\.r1\.s64 \+ (-?\d+));$')
SET = re.compile(r'(?<![\w.])(r\d+|ea)(?:\.\w+)?\s*(?:[-+*/|&^%]|<<|>>)?=(?!=)')
RETURN = re.compile(r'(?<!\w)return\b')
ADDED = re.compile(r' REX_SP_(?:LOCAL|OUT|IN|KEPT)\(\);')


def functions(lines):
    """(name, first line of the body, its end) of each function of a generated file."""
    i = 0
    while i < len(lines):
        if ro_loads.START.match(lines[i]):
            m = NAME.match(lines[i])
            j = i + 1
            while lines[j] != '}':
                j += 1
            yield m[1] or m[2], i + 1, j
            i = j
        i += 1


class State:
    """d: r1 less r1 at the function's start (None: not known); held: the locals that hold r1 at the start plus a constant, or
    ('#', a number); bottom: (a frame's address less r1 at the start, what the function wrote there: r1 less r1 at the start)."""
    __slots__ = ('d', 'held', 'bottom')

    def __init__(s, d, held, bottom):
        s.d, s.held, s.bottom = d, held, bottom

    def copy(s):
        return State(s.d, dict(s.held), s.bottom)

    def __eq__(s, o):
        return isinstance(o, State) and (s.d, s.held, s.bottom) == (o.d, o.held, o.bottom)


def meet(a, b):
    return State(a.d if a.d == b.d else None, {k: v for k, v in a.held.items() if b.held.get(k) == v},
                 a.bottom if a.bottom == b.bottom else None)


def summary(lines, lo, hi):
    """What the proof needs of a function: the blocks with only the statements about r1, the calls and the returns."""
    # (what earlier passes put before a jump or a return of the same line says nothing of r1, and hides that it is always taken)
    lines = {i: FRONT.sub(r'\t\1', lines[i]) for i in range(lo, hi)}
    flow = ro_loads.blocks_of(lines, lo, hi)
    if flow is None:
        return None
    blocks, succ = flow
    out = []
    last = max((i for i in range(lo, hi) if lines[i].startswith('\t// ')), default=lo)
    ends = lines[last].startswith(('\t// bl ', '\t// bctrl'))  # no instruction after a call: it never comes back
    given, called = set(), None
    for b in blocks:
        e = []
        for i, s, nested in b:
            m = CALL.findall(s)
            if m:
                e.append(('call', tuple(n for p, n in m)))
                called = m[-1][1]
            if s == '{':
                given = set()
            given.update(GIVEN.findall(s))
            m = AGAIN.match(s)
            # the registers handed to a helper of the function and taken back: r14 to r31 as they were (the calling convention),
            # r12 after the stack probe, which only reads it
            if m and m[1] in given and (int(m[1][1:]) >= 14 or m[1] == 'r12' and called == PROBE):
                continue
            sets = SET.findall(s)
            if WRITE.search(s):
                g = GIVE.match(s)
                if nested:
                    e.append(('lost',))
                elif TAKE.match(s):
                    e.append(('take',))
                elif g:
                    e.append(('give', g[1], int(g[2])))
                elif BACK.match(s):
                    e.append(('back',))
                else:
                    e.append(('lost',))
            elif sets:
                c, a, r, n, k = COPY.match(s), EA.match(s), EAR.match(s), NUMBER.match(s), NUMBER_OR.match(s)
                if nested or not (a or c or r or n or k):
                    e.append(('set', tuple(set(sets))))
                elif a:
                    e.append(('copy', 'ea', int(a[1])))
                elif c:
                    e.append(('copy', c[1], int(c[2] or 0)))
                elif r:
                    e.append(('frame', r[1]))
                elif n:
                    e.append(('number', n[1], int(n[2])))
                else:
                    e.append(('or', k[1], k[2], int(k[3])))
            if BOTTOM.match(s) and not nested:
                e.append(('bottom',))
            for x in OVER.findall(s):
                e.append(('over', int(x)))
            if RETURN.search(s) and not (ends and i > last):
                e.append(('return',))
        out.append(e)
    if not ends:
        out[-1].append(('end',))  # the end of the body: a return too, where a path gets there
    return out, succ


def keeps(flow, good):
    """True when r1 is what it was at the start at every return, `good`: the functions taken to give it back."""
    def run(block, st, seen=None):
        st = st.copy()
        for e in block:
            k = e[0]
            if k == 'call':
                if not all(good.get(n, True) for n in e[1]):  # (not a function of the game: the app's, the system's)
                    st.d = None
            elif k == 'take':
                v = st.held.get('ea')
                st.d = v if isinstance(v, int) else None
            elif k == 'give':
                v = st.d if e[1] == 'ctx.r1' else st.held.get(e[1])
                st.d = v + e[2] if isinstance(v, int) else None
            elif k == 'back':
                st.d = st.bottom[1] if st.bottom and st.d is not None and st.bottom[0] == st.d else None
            elif k == 'bottom':
                v = st.held.get('ea')
                st.bottom = (v, st.d) if isinstance(v, int) and st.d is not None else None
            elif k == 'over':
                if st.bottom and (st.d is None or -16 < st.d + e[1] - st.bottom[0] < 4):
                    st.bottom = None
            elif k == 'number':
                st.held[e[1]] = ('#', e[2])
            elif k == 'or':
                v = st.held.get(e[2])
                st.held.pop(e[1], None)
                if isinstance(v, tuple):
                    st.held[e[1]] = ('#', v[1] | e[3])
            elif k == 'frame':
                v = st.held.get(e[1])
                st.held.pop('ea', None)
                if isinstance(v, tuple) and st.d is not None:
                    st.held['ea'] = st.d + v[1]
            elif k == 'lost':
                st.d = None
            elif k == 'copy':
                if st.d is None:
                    st.held.pop(e[1], None)
                else:
                    st.held[e[1]] = st.d + e[2]
            elif k == 'set':
                for n in e[1]:
                    st.held.pop(n, None)
            elif seen is not None:  # a return, or the end of the body
                seen.append(st.d)
        return st
    seen = []
    for block, st in zip(flow[0], ro_loads.forward(flow, State(0, {}, None), run, meet)):
        if st is not ro_loads.TOP:
            run(block, st, seen)
    return all(d == 0 for d in seen)


def read(path):
    with open(path, encoding='utf-8', newline='') as f:
        return f.read()


def summaries(path):
    lines = read(path).split('\n')
    out = {}
    for name, lo, hi in functions(lines):
        f = summary(lines, lo, hi)
        # (two bodies of one name: the wrapper `sub_X` that hands its registers on, and `__fast_sub_X`: both must)
        out.setdefault(name, []).append(f)
    return out


def proof(files, pool):
    """The functions of the game that give r1 back."""
    flows = collections.defaultdict(list)
    for s in pool.map(summaries, files):
        for name, f in s.items():
            flows[name] += f
    good = {name: all(f is not None for f in fs) for name, fs in flows.items()}
    callers = collections.defaultdict(set)
    for name, fs in flows.items():
        for f in fs:
            for b in f[0] if f else ():
                for e in b:
                    if e[0] == 'call':
                        for n in e[1]:
                            callers[n].add(name)
    work = list(flows)
    queued = set(work)
    while work:
        n = work.pop()
        queued.discard(n)
        if good.get(n) and not all(keeps(f, good) for f in flows[n]):
            good[n] = False
            for c in callers[n]:
                if good.get(c) and c not in queued:
                    queued.add(c)
                    work.append(c)
    return good


def restore(text):
    if ' REX_SP_LOCAL();' not in text:
        return text
    return re.sub(r'(?<![\w.])sp(?=\.(?:u|s)\d)', 'ctx.r1', ADDED.sub('', text))


def rewrite(lines, lo, hi, good, hooked, stats):
    if not any(R1.search(l) for l in lines[lo:hi]) or not any(CALL.search(l) or 'REX_CALL_INDIRECT' in l for l in lines[lo:hi]):
        return
    first = next((i for i in range(lo, hi) if lines[i].startswith('\tREX_FUNC_PROLOGUE();')), None)
    if first is None or any(re.search(r'(?<![\w.])ctx\.r1(?!\.)(?!\d)|(?<![\w.>])sp\b|setjmp|longjmp', l) for l in lines[lo:hi] if not l.lstrip().startswith('//')):
        stats['left'] += 1
        return
    stats['functions'] += 1
    for i in range(lo, hi):
        l = lines[i]
        if l.lstrip().startswith('//'):
            continue
        if i == first:
            lines[i] = l + ' REX_SP_LOCAL();'
            continue
        add = ' REX_SP_OUT();' if WRITE.search(l) else ''
        calls = CALL.findall(l)
        if calls or OTHER.search(l):
            if R1.search(l):  # (sp is read again at the end of the line only)
                raise SystemExit('stack_pointer: r1 in the line of a call: ' + l)
            # `sub_X(ctx, base)` of a function the app replaces reaches the app's; REX_CALL_INDIRECT anything
            kept = calls and 'REX_CALL_INDIRECT' not in l and all(good.get(n, False) and (p or n not in hooked) for p, n in calls)
            add += ' REX_SP_KEPT();' if kept else ' REX_SP_IN();'
            stats['kept' if kept else 'read again'] += 1
        if add and ' // ' in l:
            raise SystemExit('stack_pointer: a comment after a statement: ' + l)
        lines[i] = R1.sub('sp', l) + add


def one_file(job):
    path, good, hooked, names, back = job
    old = read(path)
    new = restore(old)
    stats = collections.Counter()
    if not back:
        lines = new.split('\n')
        for name, lo, hi in list(functions(lines)):
            if names is None or name in names:
                rewrite(lines, lo, hi, good, hooked, stats)
        new = '\n'.join(lines)
    if new != old:
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(new)
    return stats


def sites():
    with open(os.path.join(HERE, 'stack_pointer_sites.txt'), encoding='utf-8') as f:
        return {l.strip() for l in f if l.strip() and l[0] != '#'}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--all', action='store_true', help='every function that calls, not only the listed ones')
    ap.add_argument('--proof', help='where to write the functions not proven to give r1 back')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, 'fnxf_xiii_recomp.*.cpp')))
    pch = os.path.join(a.gen, 'fnxf_xiii_pch.h')
    text = read(pch)
    clean = re.sub(r'\n' + re.escape(MARK) + r'.*?// stack_pointer\.py end\n', '', text, flags=re.S)
    with concurrent.futures.ProcessPoolExecutor(min(8, os.cpu_count() or 4)) as pool:
        good, hooked = {}, set()
        if not a.restore:
            import direct_calls
            hooked = set(direct_calls.hooked())
            list(pool.map(one_file, [(f, None, None, None, True) for f in files]))  # (a second run: from the code without)
            good = proof(files, pool)
            if a.proof:
                with open(a.proof, 'w', encoding='utf-8') as f:
                    f.write('\n'.join(sorted(n for n, k in good.items() if not k)))
        names = None if a.all or a.restore else sites()
        stats = collections.Counter()
        for s in pool.map(one_file, [(f, good, hooked, names, a.restore) for f in files]):
            stats += s
    if not a.restore:
        clean += '\n' + MACROS
    if clean != text:
        with open(pch, 'w', encoding='utf-8', newline='') as f:
            f.write(clean)
    if a.restore:
        print('stack_pointer: taken out')
    else:
        print('stack_pointer: %d of %d functions give r1 back; %d rewritten: %d calls after which it is kept, %d read again; %d left alone' % (
            sum(good.values()), len(good), stats['functions'], stats['kept'], stats['read again'], stats['left']))


if __name__ == '__main__':
    main()
