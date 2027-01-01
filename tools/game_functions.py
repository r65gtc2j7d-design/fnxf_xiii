#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): some of the game's functions alone, for a test on a PC that compares native code with them.

Writes to OUT the generated text of the ROOTS and of all they call directly, and for the functions named with --stub (and for
what cannot be found) a function that only counts: GAME_STUB(address) of the test runs in its place. An indirect call runs the
test's GameIndirect(ctx, base, address).

  python tools/game_functions.py --gen app/generated/default --out game.inc ADDRESS... [--registers] [--stub ADDRESS...]
"""
import argparse
import glob
import os
import re

START = re.compile(r'^(?:DEFINE_REX_FUNC\((\w+)\)|extern "C" \w+ __fast_(sub_\w+)\(.*\)) \{$')
CALL = re.compile(r'\b(?:__fast_|__imp__)?(sub_[0-9A-F]{8}|__(?:save|rest)[a-z]+_\d+)\b')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--stub', nargs='*', default=[])
    ap.add_argument('--registers', action='store_true', help='what counts only finds its arguments in ctx, and gives back its r3')
    ap.add_argument('roots', nargs='+')
    a = ap.parse_args()
    text = {}  # name: its one or two definitions
    for path in glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')):
        with open(path, encoding='utf-8') as f:
            lines = f.read().split('\n')
        start = None
        for i, l in enumerate(lines):
            if l[:1] in 'De' and (m := START.match(l)):
                start, name = i, m[1] or m[2]
            elif l == '}' and start is not None:
                text.setdefault(name, []).append('\n'.join(lines[start:i + 1]))
                start = None
    stubs, want = {'sub_' + s.upper() for s in a.stub}, ['sub_' + r.upper() for r in a.roots]
    got, missing = [], set()
    while want:
        n = want.pop()
        if n in got or n in missing:
            continue
        if n in stubs or n not in text:
            missing.add(n)
            continue
        got.append(n)
        want += [c for t in text[n] for l in t.split('\n') if not l.lstrip().startswith('//') for c in CALL.findall(l)]
    out = ['// tools/game_functions.py: %d functions of the game, %d counted only' % (len(got), len(missing)),
           '#undef REX_CALL_INDIRECT_FUNC', '#define REX_CALL_INDIRECT_FUNC(x) GameIndirect(ctx, base, uint32_t(x))']
    heads = [t.split('\n', 1)[0] for n in sorted(set(got) | missing) for t in text.get(n, [])]
    out += [h[:-2] + ';' for h in heads if h.startswith('extern')]
    for n in sorted(missing):
        k = '0x' + n[4:] + 'u'
        for t in text.get(n, ['DEFINE_REX_FUNC(%s) {' % n]):
            head = t.split('\n', 1)[0]
            given = ''.join(' ctx.%s.u64 = p_%s;' % (r, r) for r in re.findall(r' p_(r\d+)', head)) if a.registers else ''
            result = (' return %s;' % ('ctx.r3.u64' if a.registers else '0')) if head.startswith('extern "C" uint64_t') else ''
            out.append(head + given + ' GAME_STUB(%s);%s }' % (k, result))
    out += [t for n in sorted(got) for t in text[n]]
    with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(out) + '\n')
    print('game_functions: %d functions, counted only: %s' % (len(got), ' '.join(sorted(x[4:] for x in missing)) or 'none'))


if __name__ == '__main__':
    main()
