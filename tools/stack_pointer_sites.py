#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): chooses the functions tools/stack_pointer.py rewrites. Only the speed depends on the choice: the
result is the same whatever the list says.

Every generated file is compiled twice with the Switch compiler and the recorded profile: as it is, and from a copy where the pass
rewrote every function. With -dA the assembly gives each block's count. A function is listed when the second form runs less:
instructions, plus loads, plus stores, each as many times as its block ran in the recording. Functions the recording did not
run are left as they are. The compiler refuses the counts of a function whose code is not the recording's (its blocks changed):
  - counts in one form only: that is the form recorded, kept (a new list must not cost a function its profile);
  - counts in neither (a pass changed since the recording): listed, as rewriting pays on the whole (every function rewritten,
    version 33's recording: 1.4 % fewer instructions, 9.5 % fewer loads, 1.0 % more stores; the best of both, 1.8, 9.2 and -0.1).
About 13 minutes with 8 jobs; what is compiled is kept in the work folder (weights.json).

  ninja -C out/switch-o3-lto -t compdb > commands.json
  python tools/stack_pointer_sites.py --gen app/generated/default --commands commands.json --work FOLDER [--jobs 8]
"""
import argparse
import collections
import concurrent.futures
import glob
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BLOCK = re.compile(r'BLOCK \d+, count:(\d+) \(([^)]*)\)')
LABEL = re.compile(r'^([A-Za-z_]\w*(?:\.\w+)*):')
PART = re.compile(r'\.(?:cold|part|constprop|isra)[\w.]*$')


def weigh(path):
    """{function: [instructions, loads, stores]} of an assembly file written with -dA, each times its block's count; None for a
    function whose counts the compiler refused."""
    out, known, count, name = {}, set(), 0, '?'
    with open(path, encoding='utf-8', errors='replace') as f:
        for l in f:
            m = LABEL.match(l)
            if m:
                name, count = PART.sub('', m[1]), 0
            elif 'BLOCK' in l:
                m = BLOCK.search(l)
                if m:  # (without the recording's counts, the compiler writes its guess: not counted)
                    out.setdefault(name, [0, 0, 0])
                    if 'precise' in m[2] or 'adjusted' in m[2]:
                        known.add(name)
                        count = int(m[1])
                    else:
                        count = 0
            elif count and l[0] == '\t' and 'a' <= l[1] <= 'z':
                w = out[name]
                w[0] += count
                w[1] += count * l.startswith('\tld')
                w[2] += count * l.startswith('\tst')
    return {n: w if n in known else None for n, w in out.items()}


def command(entries, gen, tree, work):
    """The build's command for a generated file, for the assembly of the same file of `tree`: {name} is the file."""
    e = next(x for x in entries if re.search(r'fnxf_xiii_recomp\.0\.cpp$', x['file']))
    c = e['command']
    for option in (r' -flto\S*', r' -MD', r' -MT \S+', r' -MF \S+', r' -Winvalid-pch', r' -g1', r' -o \S+', r' -c \S+', r' -include \S*cmake_pch\.hxx'):
        c = re.sub(option, '', c)
    c = re.sub(r' -fprofile-prefix-path=\S+', lambda m: ' -fprofile-prefix-path=' + os.path.abspath(work), c)
    pch = os.path.join(work, 'pch.hxx')
    with open(pch, 'w', encoding='utf-8') as f:
        f.write('#include "%s/fnxf_xiii_pch.h"\n' % tree.replace('\\', '/'))
    c = c.replace(gen.replace('\\', '/'), tree.replace('\\', '/'))
    return c + ' -include %s -dA -S %s/{name} -o CMakeFiles/fnxf_xiii_recomp.dir/generated/default/{name}.s' % (pch.replace('\\', '/'), tree.replace('\\', '/'))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--commands')
    ap.add_argument('--work', required=True)
    ap.add_argument('--jobs', type=int, default=8)
    ap.add_argument('--out', default=os.path.join(HERE, 'stack_pointer_sites.txt'))
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    kept = os.path.join(a.work, 'weights.json')
    weights = json.load(open(kept, encoding='utf-8')) if os.path.isfile(kept) else {}
    files = sorted(os.path.basename(f) for f in glob.glob(os.path.join(a.gen, 'fnxf_xiii_recomp.*.cpp')))
    todo = [(form, f) for f in files for form in ('before', 'after') if form + ' ' + f not in weights]
    if todo:
        with open(a.commands, encoding='utf-8') as f:
            entries = json.load(f)
        commands = {}
        for form, extra in (('before', ['--restore']), ('after', ['--all'])):
            tree = os.path.join(os.path.abspath(a.work), 'tree_' + form)
            shutil.rmtree(tree, ignore_errors=True)
            shutil.copytree(a.gen, tree)
            subprocess.run([sys.executable, os.path.join(HERE, 'stack_pointer.py'), '--gen', tree] + extra, check=True)
            folder = os.path.join(os.path.abspath(a.work), form)
            os.makedirs(os.path.join(folder, 'CMakeFiles/fnxf_xiii_recomp.dir/generated/default'), exist_ok=True)
            commands[form] = folder, command(entries, os.path.abspath(a.gen), tree, folder)

        def one(job):
            form, name = job
            folder, c = commands[form]
            subprocess.run(c.replace('{name}', name), check=True, cwd=folder, creationflags=getattr(subprocess, 'BELOW_NORMAL_PRIORITY_CLASS', 0))
            s = os.path.join(folder, 'CMakeFiles/fnxf_xiii_recomp.dir/generated/default', name + '.s')
            w = weigh(s)
            os.remove(s)
            return form + ' ' + name, w
        with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
            for n, (key, w) in enumerate(pool.map(one, todo), 1):
                weights[key] = w
                if n % 24 == 0 or n == len(todo):
                    with open(kept, 'w', encoding='utf-8') as f:
                        json.dump(weights, f)
                    print('%d / %d' % (n, len(todo)), flush=True)
    chosen, total, best, forms = set(), [0, 0, 0], [0, 0, 0], collections.Counter()
    for f in files:
        before, after = weights['before ' + f], weights['after ' + f]
        for name in set(before) & set(after):
            x, y = before[name], after[name]
            forms['shorter' if x and y and sum(y) < sum(x) else 'as it is' if x and y else 'recorded rewritten' if y else 'recorded as it is' if x else 'no counts'] += 1
            take = y is not None and x is None or x is None and y is None or x and y and sum(y) < sum(x)
            if take:
                chosen.add(re.sub(r'^__(?:fast|imp)__?', '', name))
            if x and y:
                for i in range(3):
                    total[i] += x[i]
                    best[i] += (y if take else x)[i]
    with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# tools/stack_pointer.py: the functions whose compiled code runs less with the game\'s stack pointer in a local\n'
                '# (tools/stack_pointer_sites.py). Only the speed depends on this list.\n')
        f.writelines(n + '\n' for n in sorted(chosen))
    print('%d functions (%s); where both forms have counts: instructions %+.2f %%, loads %+.2f %%, stores %+.2f %%' % (
        (len(chosen), ', '.join('%s: %d' % f for f in forms.most_common())) + tuple(100 * (b / t - 1) for b, t in zip(best, total))))


if __name__ == '__main__':
    main()
