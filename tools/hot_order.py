#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): the order of the hottest functions in the program (FNXF_XIII_HOT_ORDER).

The profile-guided link puts every function that ever ran often in one 5 MB region, in the order of its parts: the code a
fight spends 90 % of its time in is spread over all of it. This writes app/hot_order.txt, the functions the console's
sampling profiler saw, the densest first (samples per byte), which the link then lays out side by side: fewer pages for
the processor's address cache to hold. The code itself is the same; only its place changes.

  python tools/hot_order.py PROFILER_LOG ELF [REPORT,REPORT...]     (the reports of the scenes to weigh; default: all)

ELF is the exact program the log was made with. Names a later build does not have are ignored by the linker.
"""
import bisect
import collections
import os
import re
import subprocess
import sys

NM = os.environ.get('NM', 'C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe')
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'app', 'hot_order.txt')


def main():
    log, elf = sys.argv[1:3]
    starts, names = [], []
    for line in subprocess.run([NM, '-n', '--defined-only', elf], capture_output=True, text=True).stdout.splitlines():
        addr, kind, name = line.split(' ', 2)
        if kind in 'tTwW' and not name.startswith('$'):
            starts.append(int(addr, 16))
            names.append(name)
    with open(log, encoding='utf-8', errors='replace') as f:
        reports = re.split(r'(?=\[cpu profile\])', f.read())[1:]
    if len(sys.argv) > 3:
        reports = [reports[int(i)] for i in sys.argv[3].split(',')]
    count = collections.Counter()
    for report in reports:
        thread = ''
        for line in report.splitlines():
            if m := re.match(r'  thread (.+?)( in slow frames)?: ', line):
                thread = '' if m.group(2) else m.group(1)
            elif thread and (m := re.match(r'\s+[\d.]+%\s+\+0x([0-9a-f]+) x(\d+)$', line)):
                count[bisect.bisect_right(starts, int(m.group(1), 16)) - 1] += int(m.group(2))
    rows = []
    for i, c in count.items():
        if c < 3:
            continue
        # several names at one address: any of them may be the section's
        first = bisect.bisect_left(starts, starts[i])
        nxt = bisect.bisect_right(starts, starts[i])
        size = (starts[nxt] if nxt < len(starts) else starts[i] + 64) - starts[i]
        for n in names[first:nxt]:
            if not n.startswith(('svc', '_start')):
                rows.append((-c / max(size, 64), n, c, size))
    rows.sort()
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        plain = dict.fromkeys(re.sub(r'\.(isra|constprop|part|lto_priv|cold)\b.*', '', n) for _, n, _, _ in rows)
        f.write('\n'.join(plain) + '\n')
    print(f'{len(rows)} functions, {sum(r[3] for r in rows) // 1024} KB, {sum(r[2] for r in rows)} samples -> {OUT}')


main()
