#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): the places tools/task_prefetch.py notes, from whole frames recorded on the console.

A build made with build_switch.py --mem-sim writes frames of the main thread, every access to the game's memory in order and
the job each belongs to (fnxf_xiii_mem_trace_N.bin, cpu/fnxf_xiii_mem_sim.cpp). The caches are played over each (32 KB 2-way,
then 1 MB 16-way: the four cores share 2 MB). A line of 64 bytes a job misses is known to the next frame when one of the
places kept touches it in that job. Kept, one after the other: the place that makes the most new lines known for each time it
runs, until PART of them are. A line first written counts for less: a store does not wait for it.
Written: function, which one of its kind in the function, the statement. The generated code must be the one the build was
made from.
  python tools/task_prefetch_sites.py --trace fnxf_xiii_mem_trace_*.bin --gen app/generated/default
"""
import hashlib
import argparse
import array
import bisect
import collections
import glob
import heapq
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
WRITTEN = 0.35  # what a line first written is worth
RUN = 40  # places that hardly run are not worth a line of the program each
START = re.compile(r'^(?:DEFINE_REX_FUNC\((sub_\w+)\)|extern "C" \w+ (__fast_sub_\w+)\(.*\)) \{$')
CALLS = re.compile(r'REX_(?:FRAME_PREFETCH|TASK_TOUCH)\((?:\d+, )*(?:[^()]|\([^()]*\))*\); ')
STORE = re.compile(r'REX_STORE_|REX_CARD\(ea\), |memset\(')


def digest(s):
    """A statement as the list names it: the list holds no code of the game."""
    return hashlib.sha1(s.encode()).hexdigest()[:16]


def address(s):
    """The guest address the statement reads or writes, as text."""
    m = re.search(r'REX_(?:LOAD|STORE)_\w+?(?:_CB\(\d+, |\()|REX_RAW_ADDR\(', s)
    if not m or 'memset' in s:
        return None
    depth, i = 1, m.end()
    while depth and not (depth == 1 and s[i] == ','):  # a store's first argument
        depth += {'(': 1, ')': -1}.get(s[i], 0)
        i += 1
    arg = s[m.end():i - (not depth)]
    return arg if ',' not in arg else None


def functions(gen):
    """name -> [(file, line of its start)], file -> lines, without what the passes that note places add."""
    starts, files = collections.defaultdict(list), {}
    for path in glob.glob(os.path.join(gen, '*_recomp.*.cpp')):
        with open(path, encoding='utf-8') as f:
            files[path] = lines = CALLS.sub('', f.read()).split('\n')
        for i, l in enumerate(lines):
            m = l.endswith('{') and START.match(l)
            if m:
                starts['__imp__' + m[1] if m[1] else m[2]].append((path, i))
    return starts, files


def misses(lines, sets, ways, state=None):
    state = state or [collections.OrderedDict() for _ in range(sets)]
    out = []
    for k, l in enumerate(lines):
        s = state[l % sets]
        if l in s:
            s.move_to_end(l)
        else:
            out.append(k)
            s[l] = 1
            if len(s) > ways:
                s.popitem(last=False)
    return out, state


def frame(path):
    with open(path, 'rb') as f:
        places, count = array.array('I', f.read(8))
        names = {}
        for _ in range(places):
            i, name, line = f.readline().split()
            names[int(i)] = (name.decode(), int(line))
        site, ea = array.array('I', f.read(4 * count)), array.array('I', f.read(4 * count))
        jobs = array.array('I', f.read(4))[0]
        jobs = array.array('I', f.read(24 * jobs))
    line = [e >> 6 for e in ea]
    first, a = misses(line, 256, 2)
    _, b = misses([line[k] for k in first], 1024, 16)  # once to fill them
    first, _ = misses(line, 256, 2, a)
    second, _ = misses([line[k] for k in first], 1024, 16, b)
    at = list(jobs[0::6]) + [count]
    return names, site, line, [first[k] for k in second], [(at[i], at[i + 1]) for i in range(len(at) - 1)]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--trace', nargs='+', required=True)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--part', type=float, default=0.85)
    ap.add_argument('--out', default=os.path.join(HERE, 'task_prefetch_sites.txt'))
    a = ap.parse_args()
    starts, files = functions(a.gen)
    text = {}

    def statement(place):
        """(function, which one, statement), or None when it holds no address."""
        if place not in text:
            name, line = place
            at = [x for x in starts.get(name, ()) if x[1] < line]
            text[place] = None
            if at:
                path, first = max(at, key=lambda x: x[1])
                lines = files[path]
                s = lines[line - 1].strip() if line <= len(lines) else ''
                if '}' not in lines[first + 1:line] and address(s):
                    text[place] = (name, sum(l.strip() == s for l in lines[first:line - 1]), s)
        return text[place]

    paths = [q for p in a.trace for q in sorted(glob.glob(p))]
    known, runs, worth, lost = collections.defaultdict(set), collections.Counter(), {}, collections.Counter()
    for n, path in enumerate(paths):
        names, site, line, miss, jobs = frame(path)
        for s in site:
            runs[names[s]] += 1 / len(paths)
        for j, (x, y) in enumerate(jobs):
            wanted = {}
            for k in miss[bisect.bisect_left(miss, x):bisect.bisect_left(miss, y)]:
                wanted.setdefault(line[k], k)
            for l, k in wanted.items():
                st = statement(names[site[k]])
                worth[n, j, l] = WRITTEN if st and STORE.search(st[2]) else 1.0
            if wanted:
                for k in range(x, y):
                    if line[k] in wanted:
                        p = names[site[k]]
                        if statement(p):
                            known[p].add((n, j, line[k]))
                        else:
                            lost[p] += 1
    total = sum(worth.values())
    have, kept, run, value = set(), [], 0, 0.0
    heap = [(-sum(worth[x] for x in v) / (runs[k] + RUN), k) for k, v in known.items() if len(v) >= 2 * len(paths)]
    heapq.heapify(heap)
    while heap and value < a.part * total:
        _, k = heapq.heappop(heap)
        gain = sum(worth[x] for x in known[k] - have)
        if gain < 2 * len(paths):
            continue
        score = -gain / (runs[k] + RUN)
        if heap and score > heap[0][0]:
            heapq.heappush(heap, (score, k))
            continue
        have |= known[k]
        value += gain
        run += runs[k]
        kept.append(k)
    with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# tools/task_prefetch_sites.py: function, which one, its statement\'s SHA-1 (16 digits: no code of the game here)\n')
        for k in kept:
            name, nth, s = statement(k)
            f.write('%s\t%d\t%s\n' % (name, nth, digest(s)))
    print('%d frames, %.0f missed lines a frame; %d places, run %.0f times a frame, make %.1f %% of them known; %d without an address'
          % (len(paths), len(worth) / len(paths), len(kept), run, 100 * len(have) / len(worth), len(lost)))


if __name__ == '__main__':
    main()
