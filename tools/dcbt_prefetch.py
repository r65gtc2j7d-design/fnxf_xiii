#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-31): the game's own prefetches (dcbt, dcbtst), which the recompiled code dropped, given back.

130 of them in 31 functions: the sound mixing, and the copy of a character's matrices, which waited for memory at each one (0.17 ms a
frame in fights, measured on the console). A line of the Xbox 360 is 128 bytes, one of the Switch 64: both halves are asked for.
A prefetch changes no register and no memory, and one of a bad address does nothing.
Works on the generated code itself (nothing of it goes in the repository).

  python tools/dcbt_prefetch.py [--remove] [FILE...]     (default: the recompiled files; a second run changes nothing)
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MARK = '// (tools/dcbt_prefetch.py)'
HEAD = re.compile(r'^(?:DEFINE_REX_FUNC\(|extern "C" )')
HINT = re.compile(r'^\t// (dcbt|dcbtst) r(\d+),r(\d+)$')


def main():
    args = sys.argv[1:]
    remove = '--remove' in args
    files = [a for a in args if a != '--remove'] or glob.glob(os.path.join(ROOT, 'app', 'generated', 'default', '*_recomp.*.cpp'))
    done = already = 0
    for path in files:
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        if '\t// dcbt' not in text:
            continue
        end = '\r\n' if '\r\n' in text else '\n'
        lines, out, local = text.split(end), [], set()
        for i, line in enumerate(lines):
            if MARK in line:
                already += 1
                if remove:
                    continue
            if HEAD.match(line) and line.endswith('{'):
                local = set()
            elif m := re.match(r'^\tPPCRegister (r\d+)\{\};', line):
                local.add(m[1])
            out.append(line)
            m = HINT.match(line)
            if not m or remove or MARK in lines[i + 1]:
                continue
            reg = lambda n: ('r%s' if 'r' + n in local else 'ctx.r%s') % n + '.u32'
            at = ' + '.join(reg(n) for k, n in enumerate(m.groups()[1:]) if k or n != '0')
            write = int(m[1] == 'dcbtst')
            out.append('\t{ const uint32_t line = (%s) & ~127u; __builtin_prefetch(REX_RAW_ADDR(line), %d); '
                       '__builtin_prefetch(REX_RAW_ADDR(line + 64), %d); }  %s' % (at, write, write, MARK))
            done += 1
        new = end.join(out)
        if new != text:
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
    print('dcbt_prefetch: %d given back, %d %s' % (done, already, 'removed' if remove else 'already there'))


main()
