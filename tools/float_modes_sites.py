#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): chooses the scalar float statements tools/float_modes.py writes in their any-mode form, from a run
of the profiling build. Only the speed depends on the choice: the result is the same whatever the list says.

Every point of the recorded code gets one of the two modes; a passage between two points in different modes costs a switch (22
cycles) each time it ran, a scalar statement in flush-on code its any-mode form (1.5 to 6 cycles), and vector arithmetic must be in
flush-on code: the cheapest choice is a minimum cut. Direct calls join the caller's points to the callee's; the mode is
taken to go through indirect calls and hooked functions. A function whose only needs are scalar ones may also take the any-mode forms for all of them, so
that its callers' mode goes through it.

  python tools/float_modes_sites.py --gen app/generated/default --gcno out/switch-pgo/CMakeFiles/fnxf_xiii_recomp.dir/generated/default
         --run pgo/run_N.fxpg [--out tools/float_modes_sites.txt]
"""
import argparse
import bisect
import collections
import concurrent.futures
import glob
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import float_modes as fm  # noqa: E402
import pgo_unpack  # noqa: E402
from ro_loads import START  # noqa: E402

SWITCH, CHECK = 22, 1.5
U32 = struct.Struct('<I').unpack_from


# ---- the profile: how often each generated line ran, and each test of the mode (line, how often, how often it switched) ----
def records(d, p):
    while p + 8 <= len(d):
        tag, n = struct.unpack_from('<Ii', d, p)
        p += 8
        yield tag, n, p
        p += max(n, 0)


def text_at(d, p):
    n = U32(d, p)[0]
    return d[p + 4:p + 4 + n].rstrip(b'\0').decode('utf-8', 'replace'), p + 4 + n


def object_counts(gcno, gcda):
    """({line: count}, [(line, times tested, times switched)], {function: (first line, last line)}) of one generated file."""
    counts, cur = {}, None
    for tag, n, p in records(gcda, 16):
        if tag == 0x01000000 and n >= 12:
            cur = U32(gcda, p)[0]
        elif tag == 0x01A10000 and n > 0:
            counts[cur] = struct.unpack_from('<%dQ' % (n // 8), gcda, p)
    _, p = text_at(gcno, 16)
    functions, f, extent = [], None, {}
    for tag, n, q in records(gcno, p + 4):
        if tag == 0x01000000:
            f = dict(id=U32(gcno, q)[0], n=0, arcs=[], lines=collections.defaultdict(list))
            functions.append(f)
            name, z = text_at(gcno, q + 12)
            source, z = text_at(gcno, z + 4)
            if '_recomp.' in source:
                extent[name] = (U32(gcno, z)[0], U32(gcno, z + 8)[0])
        elif tag == 0x01410000:
            f['n'] = U32(gcno, q)[0]
        elif tag == 0x01430000:
            f['arcs'] += [(U32(gcno, q)[0],) + struct.unpack_from('<II', gcno, k) for k in range(q + 4, q + n, 8)]
        elif tag == 0x01450000:
            b, z, name = U32(gcno, q)[0], q + 4, ''
            while z < q + n:
                v = U32(gcno, z)[0]
                z += 4
                if v:
                    f['lines'][b].append((name, v))
                elif U32(gcno, z)[0] == 0:
                    break
                else:
                    name, z = text_at(gcno, z)
                    name = 'gen' if '_recomp.' in name else name.replace('\\', '/').rsplit('/', 1)[-1]
    lines, tests = {}, []
    for f in functions:
        c = counts.get(f['id'])
        if not c:
            continue
        arcs, n = f['arcs'], f['n']
        w = solve(n, arcs, dict(zip((k for k, a in enumerate(arcs) if not a[2] & 1), c)))
        for b in range(n):
            for name, l in f['lines'][b]:
                if name == 'gen':
                    lines[l] = max(lines.get(l, 0), w[b])
        for b in range(n):
            if ('context.h', 309) in f['lines'][b] or ('context.h', 317) in f['lines'][b]:  # enable / disableFlushMode
                for s, t, _ in arcs:
                    if t == b:
                        at = [l for name, l in f['lines'][s] if name == 'gen']
                        if at:
                            tests.append((at[-1], w[s], w[b]))
                        break
    return lines, tests, extent


def solve(n, arcs, known, nodes=None):
    """The count of each block from the counted arcs (flow in = flow out)."""
    c = [known.get(k) for k in range(len(arcs))]
    out, inn = [[] for _ in range(n)], [[] for _ in range(n)]
    for k, a in enumerate(arcs):
        out[a[0]].append(k)
        inn[a[1]].append(k)
    w, work = [None] * n, list(range(n))
    while work:
        b = work.pop()
        o, i = [k for k in out[b] if c[k] is None], [k for k in inn[b] if c[k] is None]
        if w[b] is None:
            if b != 1 and not o and out[b]:
                w[b] = sum(c[k] for k in out[b])
            elif b != 0 and not i and inn[b]:
                w[b] = sum(c[k] for k in inn[b])
            else:
                continue
        if b != 1 and len(o) == 1:
            c[o[0]] = max(0, w[b] - sum(c[k] for k in out[b] if c[k] is not None))
            work += [arcs[o[0]][1], b]
        if b != 0 and len(i) == 1:
            c[i[0]] = max(0, w[b] - sum(c[k] for k in inn[b] if c[k] is not None))
            work += [arcs[i[0]][0], b]
    return [x or 0 for x in w]


# ---- the functions: their points, needs and passages ----
CALLEE = re.compile(r'(__fast_|__imp__)(sub_[0-9A-F]{8})\(ctx, base')


def line_counts(job):
    """(the file's lines, {function: (first, last line)}, {line: count}, {line: [tests of the mode, switches]}), lines from 1."""
    path, gcno, gcda = job
    lines_count, tests, extent = object_counts(gcno, gcda)
    with open(path, encoding='utf-8') as f:
        lines = f.read().split('\n')
    # The passes run since the profiling build may have added or taken out whole lines: each function is found by its name.
    here, start = {}, None
    for i, l in enumerate(lines):
        if not l.startswith('\t'):
            m = START.match(l)
            if m:
                name = re.search(r'__fast_\w+|(?<=DEFINE_REX_FUNC\()\w+', l)[0]
                start = (name if name.startswith('__fast_') else '__imp__' + name, i)
            elif l == '}' and start:
                here[start[0]] = (start[1] + 1, i + 1)
                start = None
    moved = sorted((lo, hi, here[n][0] - lo) for n, (lo, hi) in extent.items() if n in here and hi - lo == here[n][1] - here[n][0])
    first = [m[0] for m in moved]

    def now(l):
        k = bisect.bisect_right(first, l) - 1
        return l + moved[k][2] if k >= 0 and l <= moved[k][1] else None
    count = {now(l): c for l, c in lines_count.items()}
    tested = {}
    for l, e, t in tests:
        x = tested.setdefault(now(l), [0, 0])
        x[0] += e
        x[1] += t
    return lines, here, count, tested


def one_file(job):
    lines, here, count, tested = line_counts(job)
    out = []
    for name, (lo, hi) in here.items():
        out += one_function(name.replace('__imp__', ''), lines, lo, hi - 1, count, tested)
    return out


def one_function(name, lines, lo, hi, count, tested):
    ran = max((count.get(i + 1, 0) for i in range(lo, hi)), default=0)
    if not ran:
        return []
    flow = fm.blocks_of(lines, lo, hi)
    if flow is None:
        return [(name, None, None, None, ran, 0)]
    has = any(fm.SWITCH.match(l.strip()) for l in lines[lo:hi])
    ev = fm.events_of(flow)
    changed = has and ev is not None
    if ev is None:
        return [(name, None, None, None, ran, 0)]
    w = []
    for b in flow[0]:
        c = [count[i + 1] for i, _, _ in b if i + 1 in count]
        w.append(max(c, key=c.count) if c else None)
    misses = sum(tested[i + 1][1] for i in range(lo, hi) if i + 1 in tested)
    blocks, nth = [], 0
    for e, b in zip(ev, flow[0]):
        v = []
        for i, s, k, cost, _, _ in e or ():
            if k == 'kill':
                m = CALLEE.search(s)
                v.append(('call', ('__fast_' if m[1] == '__fast_' else '') + m[2] if m else None))
            else:
                v.append((k, cost, nth if k == 'f' else -1))
                nth += k == 'f'
        returns = not b or b[-1][1].startswith('return') or not flow[1][len(blocks)]
        blocks.append((v, returns))
    return [(name, blocks, flow[1], w, ran, misses if changed else -1)]


class Graph:
    """Points with a cost for each mode, passages with a weight. cut() gives the points in flush-on code of a minimum cut."""

    def __init__(self):
        self.on, self.off, self.adj = [], [], []  # the cost of the point when its mode is on / off

    def point(self):
        self.on.append(0.0)
        self.off.append(0.0)
        self.adj.append({})
        return len(self.on) - 1

    def join(self, a, b, w):
        if w and a != b:
            self.adj[a][b] = self.adj[a].get(b, 0.0) + w
            self.adj[b][a] = self.adj[b].get(a, 0.0) + w

    def cut(self):
        n, on, off, adj = len(self.on), self.on[:], self.off[:], [dict(a) for a in self.adj]
        parent = [None] * n  # a free point between at most two others takes one's mode: (the dearer passage kept whole)
        order, work = [], [p for p in range(n) if not on[p] and not off[p] and len(adj[p]) <= 2]
        while work:
            p = work.pop()
            if parent[p] is not None or on[p] or off[p] or len(adj[p]) > 2:
                continue
            near = sorted(adj[p].items(), key=lambda x: -x[1])
            parent[p] = near[0][0] if near else -1
            order.append(p)
            for q, _ in near:
                del adj[q][p]
            if len(near) == 2:
                (a, _), (b, w) = near
                adj[a][b] = adj[a].get(b, 0.0) + w
                adj[b][a] = adj[b].get(a, 0.0) + w
            for q, _ in near:
                if not on[q] and not off[q] and len(adj[q]) <= 2:
                    work.append(q)
            adj[p] = {}
        left = [p for p in range(n) if parent[p] is None]
        ix = {p: k + 2 for k, p in enumerate(left)}
        to, cap, out = [], [], [[] for _ in range(len(left) + 2)]

        def arc(a, b, c, back):
            out[a].append(len(to))
            to.append(b)
            cap.append(c)
            out[b].append(len(to))
            to.append(a)
            cap.append(back)
        for p in left:
            c = min(on[p], off[p])
            if off[p] - c > 0:
                arc(0, ix[p], off[p] - c, 0.0)  # 0: on
            if on[p] - c > 0:
                arc(ix[p], 1, on[p] - c, 0.0)
            for q, w in adj[p].items():
                if p < q:
                    arc(ix[p], ix[q], w, w)
        level = self.flow(to, cap, out)
        mode = [False] * n
        for p in left:
            mode[p] = level[ix[p]] >= 0
        for p in reversed(order):
            mode[p] = parent[p] >= 0 and mode[parent[p]]
        return mode

    @staticmethod
    def flow(to, cap, out):  # Dinic
        n = len(out)
        while True:
            level = [-1] * n
            level[0], queue = 0, collections.deque([0])
            while queue:
                a = queue.popleft()
                for e in out[a]:
                    if cap[e] > 1e-6 and level[to[e]] < 0:
                        level[to[e]] = level[a] + 1
                        queue.append(to[e])
            if level[1] < 0:
                return level
            at, path = [0] * n, []
            a = 0
            while True:
                if a == 1:
                    f = min(cap[e] for e in path)
                    for k, e in enumerate(path):
                        cap[e] -= f
                        cap[e ^ 1] += f
                    k = next(k for k, e in enumerate(path) if cap[e] <= 1e-6)
                    a = to[path[k] ^ 1]
                    del path[k:]
                    continue
                es, moved = out[a], False
                while at[a] < len(es):
                    e = es[at[a]]
                    if cap[e] > 1e-6 and level[to[e]] == level[a] + 1:
                        path.append(e)
                        a = to[e]
                        moved = True
                        break
                    at[a] += 1
                if not moved:
                    if not path:
                        break
                    e = path.pop()
                    a = to[e ^ 1]
                    at[a] += 1


def arc_counts(succ, w):
    """The count of each passage between blocks, from the blocks' counts (unknown ones worked out where they can be)."""
    n = len(succ)
    arcs = [(b, t) for b in range(n) for t in succ[b]]
    c, w = [None] * len(arcs), w[:]
    out, inn = [[] for _ in range(n)], [[] for _ in range(n)]
    for k, (b, t) in enumerate(arcs):
        out[b].append(k)
        inn[t].append(k)
    work = list(range(n))
    while work:
        b = work.pop()
        for side, far in ((out[b], 1), (inn[b], 0)):
            if not side or (far == 0 and b == 0):
                continue
            free = [k for k in side if c[k] is None]
            if w[b] is None and not free:
                w[b] = sum(c[k] for k in side)
                work += [arcs[k][j] for k in out[b] + inn[b] for j in (0, 1) if c[k] is None]
            if w[b] is not None and len(free) == 1:
                k = free[0]
                c[k] = max(0, w[b] - sum(c[j] for j in side if c[j] is not None))
                work += arcs[k]
    w = [x or 0 for x in w]
    return {(b, t): (c[k] if c[k] is not None else min(w[b], w[t])) for k, (b, t) in enumerate(arcs)}, w


def choose(functions, say=print):
    """{function: [chosen statements, how many it has]}."""
    f = {x[0]: x for x in functions if x[1] is not None}
    calls = {n: {v[1] for v, _ in ((v, 0) for vs, _ in x[1] for v in vs) if v[0] == 'call'} for n, x in f.items()}
    needs = {n: [v for vs, _ in x[1] for v in vs if v[0] != 'call'] for n, x in f.items()}
    silent = {n for n in f if not needs[n]}
    anyway = {}  # functions that take the any-mode form everywhere
    graph = None
    for turn in range(6):
        through = set(silent) | set(anyway)
        while True:  # the mode goes through a function that needs none, neither it nor what it calls
            bad = {n for n in through if any(c not in through for c in calls[n])}
            if not bad:
                break
            through -= bad
        g, entry, leave, stmts, cost_any = Graph(), {}, {}, [], 0.0
        for n in f:
            if n not in through:
                entry[n], leave[n] = g.point(), g.point()
        spots = []
        for n, x in f.items():
            if n in through:
                continue
            blocks, succ, w = x[1], x[2], x[3]
            arcs, w = arc_counts(succ, w)
            heads = [entry[n]] + [g.point() for _ in blocks[1:]]
            for b, (vs, returns) in enumerate(blocks):
                p, c = heads[b], w[b]
                for v in vs:
                    q = g.point()
                    if v[0] == 'call':
                        t = v[1]
                        if t in entry:
                            g.join(p, entry[t], SWITCH * c)
                            g.join(leave[t], q, SWITCH * c)
                        else:  # through it, or unknown (indirect, hooked): most of those do not touch the mode
                            g.join(p, q, SWITCH * c)
                    else:
                        g.join(p, q, SWITCH * c)
                        if v[0] == 'on':
                            g.off[q] = 1e15
                        elif v[0] == 'off':
                            g.on[q] = 1e15
                        elif n not in anyway:
                            g.on[q] += v[1] * c
                            stmts.append((n, v[2], q))
                    p = q
                if returns:
                    g.join(p, leave[n], SWITCH * c)
                for t in succ[b]:
                    g.join(p, heads[t], SWITCH * arcs[b, t])
            spots.append(n)
        mode = g.cut()
        cuts = sum(w for p, a in enumerate(g.adj) for q, w in a.items() if p < q and mode[p] != mode[q]) / SWITCH
        any_cost = sum(g.on[p] for p in range(len(mode)) if mode[p] and g.on[p] < 1e14) + sum(
            v[1] * c for n in anyway for (vs, _), c in zip(f[n][1], arc_counts(f[n][2], f[n][3])[1]) for v in vs if v[0] == 'f')
        say('turn %d: %.1f M switches, any-mode forms %.1f M cycles, %d functions the mode goes through (%d by choice)'
            % (turn, cuts / 1e6, any_cost / 1e6, len(through), len(anyway)))
        more = 0
        for n in f:  # scalar needs only, nothing it calls stops the mode: the any-mode forms against its callers' switches
            if n in through or n in anyway or any(v[0] != 'f' for v in needs[n]) or any(c not in through and c != n for c in calls[n]):
                continue
            x = f[n]
            w = arc_counts(x[2], x[3])[1]
            price = sum(v[1] * c for (vs, _), c in zip(x[1], w) for v in vs if v[0] == 'f')
            now = sum(w2 for p in (entry[n], leave[n]) for q, w2 in g.adj[p].items() if mode[p] != mode[q])
            now = max(now, 1.6 * SWITCH * max(0, x[5]) if not turn else 0)
            if price < 0.8 * now:
                anyway[n] = 1
                more += 1
        if not more:
            break
    chosen = collections.defaultdict(lambda: [[], 0])
    for n, k, q in stmts:
        chosen[n][1] += 1
        if mode[q]:
            chosen[n][0].append(k)
    for n in anyway:
        k = [v[2] for v in needs[n]]
        chosen[n] = [k, len(k)]
    return {n: v for n, v in chosen.items() if v[0]}


def spans(v):
    out = []
    for k in sorted(v):
        if out and out[-1][1] == k - 1:
            out[-1][1] = k
        else:
            out.append([k, k])
    return ','.join('%d-%d' % (a, b) if a != b else str(a) for a, b in out)


def jobs_of(gen, gcno, run):
    """What line_counts wants, for each generated file."""
    counts = {n.replace('\\', '/').rsplit('#', 1)[-1]: image for n, image in pgo_unpack.load_run(run)}
    jobs = []
    for path in sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))):
        n = os.path.basename(path)
        with open(os.path.join(gcno, n + '.gcno'), 'rb') as f:
            jobs.append((path, f.read(), counts[n + '.gcda']))
    return jobs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--gcno', required=True)
    ap.add_argument('--run', required=True)
    ap.add_argument('--out', default=fm.SITES)
    a = ap.parse_args()
    jobs = jobs_of(a.gen, a.gcno, a.run)
    left = fm.left_alone(a.gen)
    with concurrent.futures.ProcessPoolExecutor(min(6, os.cpu_count() or 1)) as pool:
        functions = [x if x[0].replace('__fast_', '') not in left else (x[0], None) + x[2:]
                     for r in pool.map(one_file, jobs, chunksize=4) for x in r]
    chosen = choose(functions)
    with open(a.out, 'w', encoding='utf-8', newline='') as f:
        f.write('# tools/float_modes_sites.py: function, its scalar float statements, those written in their any-mode form\n')
        for n in sorted(chosen):
            f.write('%s\t%d\t%s\n' % (n, chosen[n][1], spans(chosen[n][0])))
    print('float_modes_sites: %d statements of %d functions' % (sum(len(v[0]) for v in chosen.values()), len(chosen)))


if __name__ == '__main__':
    main()
