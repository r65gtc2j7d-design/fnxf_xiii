#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): what each job of the game's job system reads, noted now and then, so that the job's next run
can ask for all of it before it starts (cpu/fnxf_xiii_task_prefetch.cpp).

From one frame to the next, and still 20 s later in a fight, a job reads nearly the same memory (tools/task_prefetch_sites.py,
measured on the console). At each listed place, REX_TASK_TOUCH (rex/ppc/context.h) notes the address when its thread is
noting, and is one load and one branch not taken when it is not. It changes no register and no memory of the game. The call goes
on the statement's own line and is one asm statement, no branch for the compiler, so its profile (pgo/) still fits.
  python tools/task_prefetch.py --gen app/generated/default [--remove]
"""
import argparse
import collections
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from task_prefetch_sites import START, address, digest  # noqa: E402

CALL = re.compile(r'REX_TASK_TOUCH\((?:[^()]|\([^()]*\))*\); ')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--remove', action='store_true')
    a = ap.parse_args()
    want, k = collections.defaultdict(dict), 0
    with open(os.path.join(HERE, 'task_prefetch_sites.txt'), encoding='utf-8') as f:
        for l in f:
            if l.startswith('#'):
                continue
            name, nth, s = l.rstrip('\n').split('\t')
            want[name][s, int(nth)] = True
            k += 1
    done = 0
    for path in glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')):
        with open(path, encoding='utf-8', newline='') as f:
            old = f.read()
        lines = CALL.sub('', old).split('\n')
        here, seen = None, None
        for i, l in enumerate(lines):
            if l.endswith('{') and not l.startswith('\t'):
                m = START.match(l)
                name = m and ('__imp__' + m[1] if m[1] else m[2])
                here, seen = want.get(name) if m and not a.remove else None, collections.Counter()
            elif here and l.startswith('\t'):
                s = l.strip()
                call = here.get((digest(s), seen[s]))
                seen[s] += 1
                if call:
                    lines[i] = l[:len(l) - len(l.lstrip())] + 'REX_TASK_TOUCH(%s); ' % address(s) + l.lstrip()
                    done += 1
        new = '\n'.join(lines)
        if new != old:
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
    if not a.remove and done != k:
        sys.exit('task_prefetch: %d of %d places found: tools/task_prefetch_sites.txt is not of this code' % (done, k))
    print('task_prefetch: %d places' % done)


if __name__ == '__main__':
    main()
