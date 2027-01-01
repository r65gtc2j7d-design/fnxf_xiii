#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): a profile made before args_in_registers, rewritten for the code generated with it.

    python tools/pgo_convert_args.py <old run_X.fxpg> <its functions.txt.gz> <new run_Y.fxpg> <its functions.txt.gz> <out.fxpg>

args_in_registers moves the body of `__imp__sub_X` into `__fast_sub_X`: GCC finds no counts for it in an older profile,
though its blocks and branches are the same. The output holds the new run's objects and functions, each with the counts
the old run has for the function of the same name (`__fast_sub_X`: the old `__imp__sub_X`) when its control-flow
checksum and its number of counters are the same, else with zeros. Beside the new run in pgo/, pgo_unpack.py merges both:
the old run's coverage of the game is kept. The old run's pre-pass part (run_X.prepass.fxpg) is converted too.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pgo_functions as pf  # noqa: E402
import pgo_unpack as pu  # noqa: E402


def key_of(name):
    k = name.replace('\\', '/')
    k = k[len(pu.PROFILE_DIR):] if k.startswith(pu.PROFILE_DIR) else k.rsplit('/', 1)[-1]
    k = k[:-len('.gcda')] if k.endswith('.gcda') else k
    return pf._ROOT_IN_KEY.sub(lambda m: m.group(1) + m.group(3), k)  # the project's folder a few names hold


def names_of(path):
    """{object: {id: (name, its number among the object's functions of that name)}}"""
    out = {}
    for key, fns in pf.load(path)[0].items():
        seen, d = {}, {}
        for ident, _, _, name, _ in sorted(fns):
            seen[name] = seen.get(name, -1) + 1
            d[ident] = (name, seen[name])
        out[key_of(key)] = d
    return out


def blocks(image):
    """[(id, cfg checksum, the function record, [(tag, count, payload or None for zeros)])]"""
    out, pos = [], 16
    while pos + 8 <= len(image):
        tag, length = struct.unpack_from('<Ii', image, pos)
        end = pos + 8 + max(length, 0)
        if tag == pf.TAG_FUNCTION and length >= 12:
            ident, _, cfg = struct.unpack_from('<III', image, pos + 8)
            out.append((ident, cfg, image[pos:end], []))
        elif out and tag:
            out[-1][3].append((tag, abs(length), image[pos + 8:end] if length > 0 else None))
        pos = end
    return out


def convert(old_run, old_names, new_run, new_names):
    old = {}
    for name, image in old_run:
        k = key_of(name)
        for ident, cfg, _, counters in blocks(image):
            fn = old_names.get(k, {}).get(ident)
            if fn:
                old[(k, fn)] = (cfg, counters)
    out, fits, differ, absent, lost = [], 0, 0, 0, 0
    top = lambda cs: max([v for _, _, p in cs if p for v in struct.unpack('<%dQ' % (len(p) // 8), p)] or [0])
    for name, image in new_run:
        k = key_of(name)
        data = bytearray(image[:16])
        for ident, cfg, head, counters in blocks(image):
            data += head
            fn, number = new_names.get(k, {}).get(ident, (b'', 0))
            was = old.get((k, (fn.replace(b'__fast_sub_', b'__imp__sub_', 1), number)))
            if was and was[0] == cfg and [(t, n) for t, n, _ in was[1]] == [(t, n) for t, n, _ in counters]:
                fits += 1
                counters = was[1]
            else:
                if was:
                    differ += 1
                    lost += 1 if top(was[1]) else 0
                else:
                    absent += 1
                counters = [(t, n, None) for t, n, _ in counters]
            for tag, n, payload in counters:
                data += struct.pack('<Ii', tag, n if payload else -n) + (payload or b'')
        out.append((name, bytes(data)))
    print('pgo_convert_args: %d functions keep their counts, %d have another control flow (%d of them with counts), %d '
          'have no older form' % (fits, differ, lost, absent))
    return out


def write(objects, path):
    with open(path, 'wb') as f:
        f.write(b'FXPG' + struct.pack('<II', 2, len(objects)))
        for name, image in objects:
            n = name.encode('utf-8')
            f.write(struct.pack('<I', len(n)) + n + struct.pack('<I', len(image)) + image)


def main():
    if len(sys.argv) != 6:
        print(__doc__)
        return 2
    old, old_fns, new, new_fns, out = sys.argv[1:]
    old_names, new_names, new_run = names_of(old_fns), names_of(new_fns), pu.load_run(new)
    for part in ('.fxpg', '.prepass.fxpg'):
        src = old[:-len('.fxpg')] + part
        if os.path.isfile(src):
            write(convert(pu.load_run(src), old_names, new_run, new_names), out[:-len('.fxpg')] + part)
    return 0


if __name__ == '__main__':
    sys.exit(main())
