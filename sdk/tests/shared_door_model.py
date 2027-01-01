#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): every interleaving of a small model of app/src/cpu/fnxf_xiii_shared_door.h, with store buffers.

Threads that take the lock and write two words, threads that go in by the door, read these two words and write two of their own. A
store waits in its thread's buffer and reaches the memory at any later moment, in any order with the thread's stores to other
places (as on ARM), except: a release store waits for all those before it, a full barrier for all. The lock's compare-and-swap keeps
the other threads that want the lock out at once, but the readers may see it late: on ARM what follows an acquiring exclusive pair can
be read before its store is seen (hence two places: LOCK for those who take it, SEEN for those who only look).
What must hold: nobody reads the two words of another between their two writes, and a thread that waits is let go in the end.

  python shared_door_model.py            the header's protocol, then the wrong ones, which must fail
"""
import sys

LOCK, SEEN = 'lock', 'seen'
LOCK2, SEEN2 = 'lock2', 'seen2'  # the second lock, the physics' own: a reader looks at both, whoever takes either waits for the readers


def program(kind, me, readers, wrong):
    """The steps of one thread: (operation, place, value...)."""
    if kind == 'reader':
        go = [('store', 'in%d' % me, 1)]
        if wrong != 'reader fence':
            go.append(('fence',))
        if wrong != 'second lock ignored':
            go.append(('enter', SEEN2, 'in%d' % me))
        go += [('enter', SEEN, 'in%d' % me),  # 0: on; else back out, and the thread gives up (the game's own way)
               ('load', 'a'), ('load', 'b'), ('same',),
               ('store', 'p%d' % me, 1), ('store', 'q%d' % me, 1),
               ('store' if wrong == 'plain leave' else 'release', 'in%d' % me, 0)]
        return go
    lock, seen = (LOCK2, SEEN2) if kind == 'writer2' else (LOCK, SEEN)
    take = [('take', lock, seen)]
    if wrong != 'writer fence':
        take.append(('fence',))
    if wrong != 'no wait':
        take += [('wait', 'in%d' % r) for r in range(readers)]
    for r in range(readers):
        take += [('load', 'p%d' % r), ('load', 'q%d' % r), ('same',)]
    if kind == 'both':  # the game's own question: the second lock inside the first
        inner = [('take', LOCK2, SEEN2), ('fence',)] + [('wait', 'in%d' % r) for r in range(readers)]
        return take + inner + [('store', 'a', me + 1), ('store', 'b', me + 1), ('release', SEEN2, 0), ('release', LOCK2, 0),
                               ('release', SEEN, 0), ('release', LOCK, 0)]
    v = me + 1
    return take + [('store', 'a', v), ('store', 'b', v), ('release', seen, 0), ('release', lock, 0)]


def run(kinds, wrong=None):
    readers = sum(k == 'reader' for k in kinds)
    progs = [program(k, i, readers, wrong) for i, k in enumerate(kinds)]
    names = sorted({s[1] for p in progs for s in p if len(s) > 1} | {LOCK, SEEN, LOCK2, SEEN2})
    at = {n: i for i, n in enumerate(names)}
    start = (tuple([0] * len(names)), tuple((0, (), ()) for _ in kinds))  # memory; per thread: step, buffer, what it has loaded
    seen, work, ended, inside = {start}, [start], 0, 0
    while work:
        mem, threads = work.pop()
        moves = []
        for t, (pc, buf, got) in enumerate(threads):
            # a store leaves the buffer: any one with none older to the same place, a release only when it is the oldest
            for k, (where, value, rel) in enumerate(buf):
                if any(b[0] == where for b in buf[:k]) or (rel and k):
                    continue
                m = list(mem)
                m[where] = value
                moves.append((t, tuple(m), (pc, buf[:k] + buf[k + 1:], got)))
            if pc == len(progs[t]):
                continue
            op = progs[t][pc]

            def value(where):
                own = [b[1] for b in buf if b[0] == at[where]]
                return own[-1] if own else mem[at[where]]
            if op[0] in ('store', 'release'):
                moves.append((t, mem, (pc + 1, buf + ((at[op[1]], op[2], op[0] == 'release'),), got)))
            elif op[0] == 'fence':
                if not buf:
                    moves.append((t, mem, (pc + 1, buf, got)))
            elif op[0] == 'take':
                if not buf and not mem[at[op[1]]]:
                    m = list(mem)
                    m[at[op[1]]] = t + 1
                    moves.append((t, tuple(m), (pc + 1, ((at[op[2]], t + 1, False),), got)))
            elif op[0] == 'enter':
                if value(op[1]):  # held: back out, done
                    moves.append((t, mem, (len(progs[t]), buf + ((at[op[2]], 0, True),), got)))
                else:
                    inside += 1
                    moves.append((t, mem, (pc + 1, buf, got)))
            elif op[0] == 'wait':
                if not value(op[1]):
                    moves.append((t, mem, (pc + 1, buf, got)))
            elif op[0] == 'load':
                moves.append((t, mem, (pc + 1, buf, got + (value(op[1]),))))
            elif op[0] == 'same':
                if got[0] != got[1]:
                    return 'torn: thread %d (%s) saw %s' % (t, kinds[t], got), len(seen)
                moves.append((t, mem, (pc + 1, buf, ())))
        if not moves:
            if any(pc != len(progs[t]) for t, (pc, _, _) in enumerate(threads)):
                return 'stuck', len(seen)
            ended += 1
        for t, m, mine in moves:
            s = (m, threads[:t] + (mine,) + threads[t + 1:])
            if s not in seen:
                seen.add(s)
                work.append(s)
    return 'good (%d ways to end, a reader went in %d times)' % (ended, inside), len(seen)


def main():
    bad = 0
    for kinds in (['reader', 'writer'], ['reader', 'reader', 'writer'], ['reader', 'writer', 'writer'],
                  ['reader', 'writer2'], ['reader', 'reader', 'writer2'], ['reader', 'both'], ['reader', 'both', 'writer2']):
        r, n = run(kinds)
        print('%-28s %8d states: %s' % (' '.join(kinds), n, r))
        bad += not r.startswith('good')
    for wrong in ('reader fence', 'writer fence', 'no wait', 'plain leave'):
        r, n = run(['reader', 'writer'], wrong)
        print('without: %-19s %8d states: %s' % (wrong, n, r))
        bad += r.startswith('good')
    for wrong in ('reader fence', 'writer fence', 'no wait', 'second lock ignored'):
        r, n = run(['reader', 'writer2'], wrong)
        print('second lock, without: %-19s %8d states: %s' % (wrong, n, r))
        bad += r.startswith('good')
    print('all as expected' if not bad else '%d NOT as expected' % bad)
    return bad != 0


if __name__ == '__main__':
    sys.exit(main())
