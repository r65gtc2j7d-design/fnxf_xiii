#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): can the drawing of the scene be cut in two? Reads a fnxf_xiii_mem_trace_N.bin (a build made with
build_switch.py --mem-sim, cpu/fnxf_xiii_mem_sim.cpp): one frame of the main thread, every access to the game's memory in order.

sub_827E10A8 draws lists of objects, one virtual call each. For each of its calls: how many objects, and what an object reads
that an earlier object of the same call wrote (words of 4 bytes). Two halves drawn on two cores at once would each need those
words as the one core would have left them.
  python tools/mem_trace.py --trace fnxf_xiii_mem_trace_1.bin --gen app/generated/default
"""
import argparse
import array
import collections
import glob
import os
import re

LOOP = '__imp__sub_827E10A8'
NEXT = 'r29.u64 = REX_LOAD_U32(r29.u32 + 20);'
SIZES = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32': 4, 'F64': 8}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--trace', required=True)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--top', type=int, default=40)
    a = ap.parse_args()
    with open(a.trace, 'rb') as f:
        places, count = array.array('I', f.read(8))
        names = {}
        for _ in range(places):
            i, name, line = f.readline().split()
            names[int(i)] = (name.decode(), int(line))
        site = array.array('I', f.read(4 * count))
        ea = array.array('I', f.read(4 * count))
    # function -> file, from where each starts
    starts = collections.defaultdict(list)
    files = {}
    for path in glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')):
        lines = files[path] = open(path, encoding='utf-8').read().split('\n')
        for n, l in enumerate(lines):
            if l.endswith('{') and l[:1] in 'De':
                m = re.match(r'(?:DEFINE_REX_FUNC\((sub_\w+)\)|extern "C" \w+ (__fast_sub_\w+)\()', l)
                if m:
                    starts['__imp__' + m[1] if m[1] else m[2]].append((n, path))
    kind, text = {}, {}  # place -> (stores?, bytes)
    for i, (name, line) in names.items():
        at = [x for x in starts.get(name, ()) if x[0] < line]
        s = files[max(at)[1]][line - 1].strip() if at else ''
        text[i] = s
        store = bool(re.search(r'REX_STORE_|REX_CARD\(ea\), |memset\(', s))
        m = re.search(r'REX_(?:LOAD|STORE)_([UF]\d+)', s)
        size = SIZES[m[1]] if m else 128 if 'memset' in s else 16
        kind[i] = (store, size)
    ends = {i for i in names if names[i][0] == LOOP and text[i] == NEXT}
    inside = {i for i in names if names[i][0] == LOOP}
    print('%d accesses, %d places; %d ends of an object seen' % (count, places, sum(s in ends for s in site)))
    # calls of the loop: from its first access to the first access of a caller afterwards is not known here, so a call is cut
    # where the loop's first statement comes back
    first_line = min(names[i][1] for i in inside)
    first = {i for i in inside if names[i][1] == first_line}
    calls, now = [], None
    for k in range(count):
        s = site[k]
        if s in first:
            now = [k, [], None]
            calls.append(now)
        if now and s in ends:
            now[1].append(k)
    for number, (begin, marks, _) in enumerate(calls):
        if len(marks) < 8:
            print('call %d: %d objects' % (number, len(marks)))
            continue
        writer, dep, words, pairs = {}, collections.Counter(), collections.defaultdict(set), collections.Counter()
        item, where = 0, begin
        free = [True] * len(marks)
        written = collections.defaultdict(set)
        for end in marks:
            for k in range(where, end + 1):
                store, size = kind[site[k]]
                x = ea[k] & (~15 if size == 16 else ~3)
                for w in range(x, x + max(size, 4), 4):
                    if store:
                        writer[w] = item
                        written[w].add(item)
                    elif w in writer and writer[w] != item:
                        dep[site[k], w] += 1
                        words[w].add(item)
                        pairs[item - writer[w]] += 1
                        free[item] = False
            where = end + 1
            item += 1
        print('call %d: %d objects, %d accesses; %d words written, %d by several objects; %d words an object reads from an '
              'earlier one, %d objects read none' % (number, item, marks[-1] - begin, len(writer),
                                                     sum(len(v) > 1 for v in written.values()), len(words), sum(free)))
        zone = collections.Counter('game image' if 0x82000000 <= w < 0x83000000 else 'stack or heap %02X' % (w >> 24) for w in words)
        print('  where:', dict(zone.most_common(8)))
        for w, v in sorted(words.items(), key=lambda x: -len(x[1]))[:a.top]:
            i = next(p for p, x in dep if x == w)
            print('  %08X read by %3d objects, written by %3d  %s:%d  %s'
                  % (w, len(v), len(written[w]), names[i][0], names[i][1], text[i][:90]))


if __name__ == '__main__':
    main()
