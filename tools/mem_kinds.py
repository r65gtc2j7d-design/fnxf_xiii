#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-30): which lines of the generated code write to the game's memory, and how much, for a --mem-sim build.

  python tools/mem_kinds.py --gen app/generated/default --out fnxf_xiii_mem_kinds.bin
To copy beside the game (sdmc:/switch/fnxf_xiii/); read by app/src/cpu/fnxf_xiii_job_check.cpp. A number of entries (32 bits), then
the entries in order, 64 bits each: hash of (function, line) << 16 | writes << 8 | bytes. Reads of 4 bytes or less are left out.
"""
import argparse
import array
import glob
import re

SIZE = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32': 4, 'F64': 8}
START = re.compile(r'(?:DEFINE_REX_FUNC\((sub_\w+)\)|extern "C" \w+ (__fast_sub_\w+)\()')
CALL = re.compile(r'REX_TASK_TOUCH\((?:[^()]|\([^()]*\))*\); ')
ACCESS = re.compile(r'REX_(?:LOAD|STORE)_([UF]\d+)')
WRITE = re.compile(r'REX_STORE_|REX_CARD\(ea\), |memset\(')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    out = {}
    clash = 0
    for path in glob.glob(a.gen + '/*_recomp.*.cpp'):
        name = 0
        for n, text in enumerate(open(path, encoding='utf-8'), 1):
            if text[:1] in 'De' and text.endswith('{\n'):
                m = START.match(text)
                if m:
                    name = 2166136261
                    for b in (('__imp__' + m[1]) if m[1] else m[2]).encode():
                        name = (name ^ b) * 16777619 & 0xFFFFFFFF
                continue
            if 'REX_' not in text and 'memset(' not in text:
                continue
            text = CALL.sub('', text)
            m = ACCESS.search(text)
            if not m and 'REX_RAW_ADDR' not in text and 'REX_CARD' not in text and 'memset(' not in text and 'REX_ADDR_D' not in text:
                continue
            write = bool(WRITE.search(text))
            size = SIZE[m[1]] if m else 128 if 'memset' in text else 16
            if not write and size <= 4:
                continue
            h, k = name, n
            for _ in range(4):
                h = (h ^ (k & 255)) * 16777619 & 0xFFFFFFFF
                k >>= 8
            v = h << 16 | write << 8 | size
            if h in out and out[h] != v:
                clash += 1
                v |= out[h] & 256
            out[h] = v
    v = array.array('Q', sorted(out.values()))
    with open(a.out, 'wb') as f:
        array.array('I', [len(v)]).tofile(f)
        v.tofile(f)
    print(f'mem_kinds: {len(v)} places, {sum(x >> 8 & 1 for x in v)} write, {clash} share a number')


if __name__ == '__main__':
    main()
