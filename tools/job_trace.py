#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): reads the [jobtrace] lines of a game log (fnxf_xiii_diag_job_trace).

For each recorded frame: one row per level of the job system, in order: when it starts, how long it lasts, what the main
thread does in it (its own jobs, shared jobs, waits) and how much the workers run. Then the jobs, longest first.
  python tools/job_trace.py LOG [--last N] [--jobs N] [--after HH:MM:SS] [--before HH:MM:SS] [--over MS] [--under MS]
--over / --under: only the frames longer / shorter than this (fnxf_xiii_diag_job_trace_slow records the slow ones).
"""
import argparse
import collections
import re


def traces(path, after, before):
    cur = None
    for line in open(path, encoding='utf-8', errors='replace'):
        if '[jobtrace]' not in line:
            continue
        t = line[12:20]
        body = line.split('[jobtrace]', 1)[1].strip()
        if body.startswith('begin'):
            m = re.search(r'frames of (\d+) and (\d+) us', body)
            cur = [t, [int(m[1]) / 1000, int(m[2]) / 1000], []]
        elif body == 'end':
            if cur and (not after or cur[0] >= after) and (not before or cur[0] <= before):
                yield cur
            cur = None
        elif cur is not None:
            for w in body.split():
                k, f = w[0], w[1:].split(',')
                cur[2].append((k, int(f[0]), int(f[1]), int(f[2]), int(f[3]) / 1e4, int(f[4]) / 1e4) + tuple(f[5:8]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--last', type=int, default=0)
    ap.add_argument('--jobs', type=int, default=30)
    ap.add_argument('--after', default='')
    ap.add_argument('--before', default='')
    ap.add_argument('--over', type=float, default=0)
    ap.add_argument('--under', type=float, default=1e9)
    a = ap.parse_args()
    all_traces = list(traces(a.log, a.after, a.before))[-a.last:]
    levels = collections.defaultdict(lambda: collections.Counter())
    jobs = collections.defaultdict(lambda: [0, 0.0, 0, 0.0, set(), 0.0])
    frames = 0
    for t, lengths, events in all_traces:
        # the main thread is the one that yields in the job wait, else the one with the most own-list time on list 0
        votes = collections.Counter(e[1] for e in events if e[0] == 'Y') or \
            collections.Counter(e[1] for e in events if e[0] == 'J' and e[3] == 0)
        main_thread = votes.most_common(1)[0][0]
        begin = 0.0
        for length in lengths:
            if not a.over <= length < a.under:
                begin += length
                continue
            frames += 1
            inside = [e for e in events if begin <= e[4] < begin + length]
            mine = sorted((e for e in inside if e[1] == main_thread), key=lambda e: e[4])
            level, seen = None, collections.Counter()
            starts = {}
            for e in mine:
                if e[0] == 'J' and e[2] != level:
                    level = e[2]
                    starts.setdefault(level, e[4] - begin)
            order = sorted(starts, key=starts.get)
            ends = {l: (starts[order[i + 1]] if i + 1 < len(order) else length) for i, l in enumerate(order)}
            for l in order:
                c = levels[l]
                c['n'] += 1
                c['start'] += starts[l]
                c['length'] += ends[l] - starts[l]
                for e in inside:
                    at = e[4] - begin
                    if e[1] == main_thread:
                        if not starts[l] <= at < ends[l]:
                            continue
                        c[{'J': 'own' if e[3] == 0 else 'shared', 'Y': 'yield', 'B': 'vfx', 'F': 'fence',
                           'M': 'mutex'}[e[0]]] += e[5]
                    elif e[0] == 'J' and e[2] == l:
                        c['workers'] += e[5]
                        c['longest'] = max(c['longest'], e[5])
            for e in inside:
                if e[0] != 'J':
                    continue
                j = jobs[(e[6], e[7], e[8])]
                j[0] += 1
                j[1] += e[5]
                j[5] = max(j[5], e[5])
                j[4].add(e[2])
                if e[1] == main_thread:
                    j[2] += 1
                    j[3] += e[5]
            begin += length
    if not frames:
        print('no [jobtrace] here')
        return
    print('%d traces, %d frames; ms a frame' % (len(all_traces), frames))
    keys = ('length', 'own', 'shared', 'yield', 'vfx', 'fence', 'mutex', 'workers')
    print('%5s %4s %7s' % ('level', 'seen', 'start') + ''.join('%8s' % k for k in keys) + ' longest(worker)')
    total = collections.Counter()
    for l, c in sorted(levels.items(), key=lambda x: x[1]['start'] / x[1]['n']):
        print('%5d %4d %7.2f' % (l, c['n'], c['start'] / c['n']) +
              ''.join('%8.2f' % (c[k] / frames) for k in keys) + '%8.2f' % c['longest'])
        for k in keys:
            total[k] += c[k] / frames
    print('%5s %4s %7s' % ('all', '', '') + ''.join('%8.2f' % total[k] for k in keys))
    print('(waits for the vfx threads, the fence and the mutexes happen inside the jobs: they are in own / shared too)')
    print('\n%-28s %6s %8s %8s %8s %8s  levels' % ('thunk object function', 'jobs', 'ms', 'main n', 'main ms', 'longest'))
    for k, j in sorted(jobs.items(), key=lambda x: -x[1][3])[:a.jobs]:
        print('%-28s %6.1f %8.3f %8.1f %8.3f %8.2f  %s' % (' '.join(k), j[0] / frames, j[1] / frames, j[2] / frames,
                                                         j[3] / frames, j[5], ','.join(map(str, sorted(j[4])))))


if __name__ == '__main__':
    main()
