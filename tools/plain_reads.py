#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): the game's memory reads as plain C++ reads, a build option (FNXF_XIII_PLAIN_READS, OFF).

The generator reads the game's memory through `volatile` pointers: the compiler must issue every read, in the order
written, and may not keep a value it has just read. NFS-Carbon-NX (zofo007) and GTA4NX (kabba536) read it plainly;
Carbon measured +1.3 and +3.5 % fps on its console (CPU at 1428 MHz). Their idea, written again for this tree.

What `volatile` does NOT give, with or without this pass: an order between two threads. The ARM processor already
reorders these reads and writes. That order comes from the game's own barriers (sync, lwsync, eieio, lwarx / stwcx.),
which are compiler barriers too and stay where they are. What it does give, and what this pass has to keep:
  - a loop that waits for another thread reads again at every turn: every loop header gets REX_PLAIN_BARRIER(), which
    tells the compiler that the whole of the game's memory may have changed. It is no instruction;
  - the same for a caller's loop around an inlined function, or a function that calls itself: every function begins
    with such a barrier (the ones with arguments in registers already do);
  - reads around a synchronisation: a function with a barrier, an atomic access, the global lock or a time read, and a
    function with a loop that only reads and tests, keeps volatile reads throughout (REX_GQ).
Writes stay volatile everywhere. REX_MM_* (device registers) stay volatile.

Without REX_PLAIN_READS the barriers are empty and REX_GQ is `volatile`: the code is what it was before this pass.

Idempotent: a run first takes its own lines out. Last of the passes (tools/post_codegen_switch.py).
  python tools/plain_reads.py --gen app/generated/default [--undo] [--check]
"""
import argparse
import concurrent.futures as cf
import glob
import os
import re
import sys

BARRIER = '\tREX_PLAIN_BARRIER();\n'
STRICT_ON = '#undef REX_GQ\n#define REX_GQ volatile  // plain_reads.py\n'
STRICT_OFF = '#undef REX_GQ\n#define REX_GQ REX_GQ_DEFAULT  // plain_reads.py\n'
MARKER = '// perf/exact-cpu: plain reads of the game\'s memory (tools/plain_reads.py)\n'
END = '// (end of the macros of tools/plain_reads.py)\n'
MACROS = MARKER + '''#if defined(REX_PLAIN_READS)
#define REX_GQ_DEFAULT
#define REX_PLAIN_BARRIER() __asm__ __volatile__("" : "+m"(*(uint8_t (*)[0x100000000ull])base))
#else
#define REX_GQ_DEFAULT volatile
#define REX_PLAIN_BARRIER() ((void)0)
#endif
#define REX_GQ REX_GQ_DEFAULT
''' + END
F32_OLD = '#define REX_LOAD_F32(x) RexFloatFromBigEndian(base + (u32)(x) + REX_PHYS_HOST_OFFSET(x))\n'
F32_NEW = '''#if defined(REX_PLAIN_READS)  // plain_reads.py
[[gnu::always_inline]] static inline float RexFloatSwapped(const float f) noexcept {
  const float32x2_t v = vset_lane_f32(f, vdup_n_f32(0.0f), 0);
  return vget_lane_f32(vreinterpret_f32_u8(vrev32_u8(vreinterpret_u8_f32(v))), 0);
}
#define REX_LOAD_F32(x) RexFloatSwapped(*(const REX_GQ float*)(base + (u32)(x) + REX_PHYS_HOST_OFFSET(x)))
#else  // plain_reads.py
''' + F32_OLD + '#endif  // plain_reads.py\n'

FUNC = re.compile(r'^(?:DEFINE_REX_FUNC\((\w+)\) \{|extern "C" \w+ (__fast_\w+)\(.*\) \{)$', re.M)
SYNC = re.compile(r'atomic_thread_fence|REX_ENTER_GLOBAL_LOCK|REX_CHECK_GLOBAL_LOCK|REX_GUEST_CAS|REX_SYNC_CAS|__sync_|'
                  r'reserve_valid|db16cyc|mftb|rdtsc|REX_MM_')
LABEL = re.compile(r'^(loc_[0-9A-Fa-f]+):', re.M)
JUMP = re.compile(r'^(loc_[0-9A-Fa-f]+):|goto (loc_[0-9A-Fa-f]+);', re.M)
CALLS = re.compile(r'\(ctx, base|REX_CALL_INDIRECT|REX_STORE|REX_STV|_store_')
COUNTS = re.compile(r'// (?:addi?|addic|subf|subfc|subfic|lbzu|lhzu|lwzu|ldu|lfsu|bdnz\w*)\b')
PROLOGUE = '\tREX_FUNC_PROLOGUE();\n'
OWN = 'asm volatile("" ::: "memory");'


def undo(text):
    return text.replace(BARRIER, '').replace(STRICT_ON, '').replace(STRICT_OFF, '')


def function(text, stats):
    seen, heads, strict = {}, set(), bool(SYNC.search(text))
    for m in JUMP.finditer(text):
        if m[1]:
            seen[m[1]] = m.start()
        elif m[2] in seen:
            heads.add(m[2])
            body = text[seen[m[2]]:m.start()]
            # A loop that only reads and tests, with nothing that counts or advances: it waits for someone.
            if 'REX_LOAD' in body and not CALLS.search(body) and not COUNTS.search(body):
                strict = True
    if heads:
        def head(m):
            return m[0] + ('\n' + BARRIER.rstrip('\n') if m[1] in heads else '')
        text = LABEL.sub(head, text)
        stats['loops'] += len(heads)
    if OWN not in text[:400] and PROLOGUE in text:
        text = text.replace(PROLOGUE, PROLOGUE + BARRIER, 1)
    stats['functions'] += 1
    if strict:
        stats['strict'] += 1
        text = STRICT_ON + text.rstrip('\n') + '\n' + STRICT_OFF + '\n'
    return text


def process(path, undo_only, check):
    with open(path, encoding='utf-8', newline='') as f:
        old = f.read()
    stats = {'functions': 0, 'strict': 0, 'loops': 0}
    text = undo(old)
    if not undo_only:
        starts = [m.start() for m in FUNC.finditer(text)]
        if starts:
            out = [text[:starts[0]]]
            for a, b in zip(starts, starts[1:] + [len(text)]):
                out.append(function(text[a:b], stats))
            text = ''.join(out)
    if text != old and not check:
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(text)
    return text != old, stats


def pch_text(text):
    a = text.find(MARKER)
    if a >= 0:
        text = text[:a] + text[text.index(END, a) + len(END):]
    text = text.replace(F32_NEW, F32_OLD)
    return re.sub(r'^(#define REX_LOAD_(?:D_)?U\d+\(.*)\(REX_GQ u', r'\1(volatile u', text, flags=re.M)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--undo', action='store_true')
    ap.add_argument('--check', action='store_true', help='write nothing')
    a = ap.parse_args()
    pchs = glob.glob(os.path.join(a.gen, '*_pch.h'))
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp*.cpp')))
    if len(pchs) != 1 or not files:
        sys.exit('ERROR (post-codegen patch): plain_reads: no *_recomp*.cpp or no single *_pch.h in %s' % a.gen)
    with open(pchs[0], encoding='utf-8', newline='') as f:
        old = f.read()
    new = pch_text(old)
    if not a.undo:
        new, n = re.subn(r'^(#define REX_LOAD_(?:D_)?U\d+\(.*)\(volatile u', r'\1(REX_GQ u', new, flags=re.M)
        at = new.find('#define REX_LOAD_U8(x)')
        if n != 8 or at < 0 or new.count(F32_OLD) != 1:
            sys.exit('ERROR (post-codegen patch): plain_reads: the pch changed (%d read macros, float read %d)'
                     % (n, new.count(F32_OLD)))
        new = new[:at] + MACROS + new[at:]
        new = new.replace(F32_OLD, F32_NEW)
    if new != old and not a.check:
        with open(pchs[0], 'w', encoding='utf-8', newline='') as f:
            f.write(new)
    total, changed = {'functions': 0, 'strict': 0, 'loops': 0}, 0
    with cf.ProcessPoolExecutor(min(8, os.cpu_count() or 4)) as ex:
        for c, s in ex.map(process, files, [a.undo] * len(files), [a.check] * len(files), chunksize=4):
            changed += c
            for k in total:
                total[k] += s[k]
    print('plain_reads%s: %d functions, %d keep volatile reads, %d loop headers, %d files %s' %
          (' (undo)' if a.undo else '', total['functions'], total['strict'], total['loops'], changed,
           'would change' if a.check else 'written'))


if __name__ == '__main__':
    main()
