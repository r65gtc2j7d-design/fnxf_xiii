#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): the functions that keep the old calling convention under args_in_registers.

The generator's args_in_registers passes r3-r10, f1-f13 and lr of direct calls as C++ arguments. A function our own code
replaces or calls must keep `sub_X(ctx, base)`: this writes every game address the app or SDK sources, the hook tomls or
app/CMakeLists.txt name (comments included: more than needed, and safe) to app/args_in_registers_exclude.txt,
which the manifest names (args_in_registers_exclude_file).

  python tools/args_exclude.py          write the list (only when it changed)
  python tools/args_exclude.py --check  exit 1 when a function in the sources is missing from it
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import direct_calls

OUT = os.path.join(direct_calls.APP, 'args_in_registers_exclude.txt')
TEXT = ('.cpp', '.cc', '.c', '.h', '.hpp', '.inc', '.toml', '.txt')


# setjmp and longjmp, which the generator replaces (app/overrides.toml; its other addresses are function boundaries)
ALWAYS = ('sub_82A23B80', 'sub_82A23860')


def named():
    names = set(ALWAYS)
    for root in direct_calls.SOURCES:
        paths = [root] if os.path.isfile(root) else [os.path.join(d, f) for d, _, fs in os.walk(root) for f in fs]
        for p in paths:
            if p.endswith(TEXT) and not p.endswith('_all.inc') and os.path.isfile(p):
                with open(p, encoding='utf-8', errors='replace') as f:
                    names |= {'sub_' + m.upper() for m in
                              re.findall(r'(?<![0-9A-Fa-f])(82[0-9A-Fa-f]{6})(?![0-9A-Fa-f])', f.read())}
    return names


def write():
    """True when the list changed (the code must be generated again)."""
    want = named()
    have = set(open(OUT, encoding='utf-8').read().split()) if os.path.isfile(OUT) else set()
    if want != have:
        with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(sorted(want)) + '\n')
    print('args_exclude: %d functions keep the old calling convention%s'
          % (len(want), '' if want != have else ' (unchanged)'))
    return want != have


def main():
    if '--check' not in sys.argv[1:]:
        write()
        return
    have = set(open(OUT, encoding='utf-8').read().split()) if os.path.isfile(OUT) else set()
    missing = direct_calls.hooked() - have
    if missing:
        sys.exit('args_exclude: replaced functions missing from %s: %s' % (OUT, ' '.join(sorted(missing)[:10])))


if __name__ == '__main__':
    main()
