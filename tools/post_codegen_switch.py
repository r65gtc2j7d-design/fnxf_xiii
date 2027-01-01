#!/usr/bin/env python3
"""fnxf_xiii (2026-10-23): the post-codegen passes of the Switch build, only those proven exact on this tree.

Each was checked the same way: the processed tree against a fresh codegen, line by line, every changed line turned
back into its original by the pass's own definition; and the new form against the old on AArch64 with the Switch
compiler and flags (qemu-aarch64):
  - vec_byteswap.py       guest vector byte reversals without the table lookup (66,563 sites) and the mask-table
                          shuffles as one TBL (4,751): every table row, 3.3M comparisons, 0 differences;
  - vperm_one_source.py   a vperm of one register as one TBL (1,525): every control byte in every lane, 0 differences;
  - float_loads.py        single-precision loads swapped in the vector unit (35,567; the load kept volatile, as every
                          guest load here): 16M loads, flush to zero off and on, 0 differences; the integer statement
                          it removes is never read again (checked over all 36,173 sites);
  - vsel_neon.py          vsel as one NEON bit select (3,022): 1M comparisons, 0 differences;
  - vec_neon_forms.py     (2026-10-24) vslw without simde's second count check (485), vupkd3d128 types 0 and 4 as
                          TBL / SXTL (887), the scaled vcsxwfp / vcuxwfp as one SCVTF #n (736): 124M comparisons
                          (every rounding mode, flush to zero off and on), 0 differences
                          (sdk/tests/vec_neon_forms_test.cpp);
  - store_cards.py        (2026-10-24, last) every guest store outside the stack also zeroes its 4 KB page's card
                          (131,243 scalar, 32,195 vector, 445 stwcx./stdcx., 36 dcbz; 134,950 stack stores left plain),
                          so Renut proves its cached vertex, index and texture copies by the cards instead of hashing
                          them again (fnxf_xiii_renut_store_cards). A card is a byte in the guest window's first MB, which
                          the game never uses: the game's own memory is written exactly as before. The host writers of
                          guest memory mark theirs too (the SDK's CRT hooks and file reads, fnxf_xiii_native_crt / _zlib /
                          _vmath, the memexport results); fnxf_xiii_renut_store_cards_verify=true hashes every copy the
                          cards prove and logs any that changed under clean cards ("[cards] ... marks none").
  - direct_calls.py       (2026-12-28) 131,562 calls of sub_X, a weak alias of __imp__sub_X, call __imp__sub_X unless a
                          hook replaces sub_X. Checked on the linked 1.0.2 ELF: the 76 functions a hook replaces are all
                          among the 264 names the pass leaves alone, and the other 43,886 aliases have the address of
                          their function. The stamp below holds the hooked names too, so a new hook runs the passes again.
The other steps of tools/post_codegen.py are not run: they were written for an older layout of the generated code and
none has been checked on this one.

Every pass is idempotent; a second run changes nothing. Run on a fresh codegen (build_switch.py does).
  python tools/post_codegen_switch.py --gen app/generated/default [--force]

fnxf_xiii (2026-10-25): skipped when nothing changed since its last run: post_codegen_switch.stamp in the generated
folder holds what the tree looked like when the passes finished (the number of generated .cpp / .h files, the latest
modification time among them, their total size) and a hash of the pass scripts. A codegen that wrote any file, a
changed pass, or a file edited by hand runs them all again (on the whole tree: they are idempotent); --force always.
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
IMAGE = os.path.join(os.path.dirname(TOOLS), 'out', 'default_image.bin')  # build_switch.py has the code generator write it
PASSES = ['stack_forward.py --restore', 'sp_args.py --restore',  # perf/exact-cpu (2026-12-31): written over stack_pointer.py's
          'stack_pointer.py --restore',  # perf/exact-cpu (2026-12-30): the other passes see ctx.r1
          'float_modes.py --restore',  # perf/exact-cpu (2026-12-30): the other passes see the generator's float mode switches
          'task_prefetch.py --remove',  # perf/exact-cpu (2026-12-30): the other passes see the code without it
          'vec_splats.py --restore',
          'vec_locals.py --restore',  # the other passes see the registers where the generator put them
          'dead_lr_stores.py --restore',  # fnxf_xiii (2026-12-19, from mf2_nx): the other passes see the generator's return-address stores
          # perf/exact-cpu (2026-12-28): calls of functions nothing replaces go to the function itself, not to its weak
          # alias: the same function at the same address, but one GCC may inline (dead_lr_stores.py reads them too)
          'direct_calls.py --redo',
          'vec_byteswap.py', 'vperm_one_source.py', 'float_loads.py', 'vsel_neon.py', 'vec_neon_forms.py',
          # perf/exact-cpu (2026-12-30): loads of the executable's read-only data as constants (-DREX_RO_CONSTANTS_OFF: loads)
          'ro_loads.py --image ' + IMAGE,
          # fnxf_xiii (2026-12-19, from mf2_nx): return-address stores nothing reads left out (REX_LR_DEAD; after direct_calls and
          # the locals where they run)
          'dead_lr_stores.py',
          'store_cards.py',
          # perf/exact-cpu (2026-12-29): the places a build with plain guest reads needs (FNXF_XIII_PLAIN_READS, OFF: the
          # same code as before)
          'plain_reads.py',
          # perf/exact-cpu (2026-12-30): two calls around the lock of the physics in the function that moves a character
          # (fnxf_xiii_shared_contact_queries, off: the code as generated)
          'contact_queries.py',
          # perf/exact-cpu (2026-12-29), the last, on the final text: v0-v31 and v64-v127 as locals, stored where the whole
          # program may read them (-DREX_VEC_LOCALS_OFF: as before). tools/args_difftest with its masks.
          'vec_locals.py --image ' + IMAGE,
          # perf/exact-cpu (2026-12-30): vrefp / vrsqrtefp of four equal words, once (-DREX_VEC_SPLATS_OFF: the vector forms)
          'vec_splats.py',
          # perf/exact-cpu (2026-12-29): two calls into the interface animations' code (fnxf_xiii_native_ui_walk, off: the loop
          # as generated)
          'ui_walk.py',
          # perf/exact-cpu (2026-12-30): two calls into the loops where the effect threads take the next effect
          # (fnxf_xiii_native_effect_take, fnxf_xiii_effect_prefetch; off: the code as generated)
          'effect_take.py',
          # perf/exact-cpu (2026-12-30): what each job of the game reads, noted now and then (fnxf_xiii_task_prefetch, 0: never)
          'task_prefetch.py',
          # perf/exact-cpu (2026-12-30), the last, on the final text: the float mode switches the code needs, and the scalar
          # statements that do without (-DREX_FLOAT_MODES_OFF: the generator's)
          'float_modes.py',
          # perf/exact-cpu (2026-12-30), after it: the game's stack pointer in a local, in the functions listed, kept after the calls
          # proven to give it back (-DREX_STACK_POINTER_OFF: ctx.r1, the code as it was)
          'stack_pointer.py',
          # perf/exact-cpu (2026-12-31), after it (its proof): the stack pointer as an argument of the direct calls, ctx.r1
          # written where somebody reads it (-DREX_SP_ARGS_OFF: ctx.r1)
          'sp_args.py',
          # perf/exact-cpu (2026-12-31): vectors built word by word on the game's stack taken from the registers
          # (-DREX_STACK_FORWARD_OFF: read back from the stack)
          'stack_forward.py']


STAMP = 'post_codegen_switch.stamp'


def tree_state(gen):
    """The generated .cpp / .h files: count, latest modification time (ns), total size."""
    count = size = latest = 0
    with os.scandir(gen) as it:
        for e in it:
            if e.is_file() and e.name.endswith(('.cpp', '.h')):
                st = e.stat()
                count += 1
                size += st.st_size
                latest = max(latest, st.st_mtime_ns)
    return {'files': count, 'latest_mtime_ns': latest, 'bytes': size}


def scripts_hash():
    h = hashlib.sha256()
    # fnxf_xiii (2026-12-19, from mf2_nx): a pass may carry arguments ('dead_lr_stores.py --restore'): its script's name
    for name in sorted(set(p.split()[0] for p in PASSES) | {os.path.basename(__file__)}):
        for name in (name, name.replace('.py', '_sites.txt')):  # the script, and the places it is given
            if os.path.isfile(os.path.join(TOOLS, name)):
                with open(os.path.join(TOOLS, name), 'rb') as f:
                    h.update(name.encode() + b'\0' + f.read())
    return h.hexdigest()


def has_fast_calls(gen):
    """True for a tree generated with args_in_registers."""
    for n in sorted(os.listdir(gen)):
        if n.endswith('.cpp') and '_recomp' in n:
            with open(os.path.join(gen, n), encoding='utf-8') as f:
                if ' __fast_sub_' in f.read():
                    return True
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--force', action='store_true', help='run the passes even when the stamp says nothing changed')
    a = ap.parse_args()
    stamp_path = os.path.join(a.gen, STAMP)
    sys.path.insert(0, TOOLS)
    import direct_calls
    hooks = hashlib.sha256('\n'.join(sorted(direct_calls.hooked())).encode()).hexdigest()
    want = {'scripts': scripts_hash(), 'tree': tree_state(a.gen), 'hooks': hooks}
    if not a.force and os.path.isfile(stamp_path):
        try:
            with open(stamp_path, encoding='utf-8') as f:
                have = json.load(f)
        except (OSError, ValueError):
            have = None
        if have == want:
            print('post_codegen_switch: up to date (nothing generated or changed since the last run; --force to run)')
            return
    # A run that stops half way must not leave a stamp saying it finished.
    if os.path.isfile(stamp_path):
        os.remove(stamp_path)
    # perf/exact-cpu (2026-12-29): with args_in_registers lr is a C++ value the compiler drops by itself, and
    # dead_lr_stores.py does not see that a `sub_X` wrapper hands ctx.lr on: it left out return addresses the callee
    # saves on its stack (tools/args_difftest: 3 275 of 44 495 functions). Not run on such a tree.
    fast = has_fast_calls(a.gen)
    passes = [p for p in PASSES if not (fast and p == 'dead_lr_stores.py')]
    for p in passes:
        parts = p.split(' ', 2)  # fnxf_xiii (2026-12-19): the script, then its own arguments (a path may hold spaces)
        r = subprocess.run([sys.executable, os.path.join(TOOLS, parts[0]), '--gen', a.gen] + parts[1:])
        if r.returncode != 0:
            sys.exit('post_codegen_switch: %s failed (%d)' % (p, r.returncode))
    # The generated pch must have every pass's definitions (a pass that rewrote the code without its macro breaks the
    # build only much later).
    pchs = [f for f in os.listdir(a.gen) if f.endswith('_pch.h')]
    pch = open(os.path.join(a.gen, pchs[0]), encoding='utf-8').read()
    for macro in ('REX_BSWAP128', 'REX_SHUFFLE_TABLE', 'REX_VPERM1', 'REX_LOAD_F32', 'REX_VSEL', 'REX_SLLV31',
                  'REX_CVT_SCALED', 'REX_VUPKD3D_COLOR', 'REX_CARD', 'REX_PLAIN_BARRIER', 'REX_VL_DECL', 'REX_RO_F32', 'REX_FM_NEW', 'REX_SP_LOCAL') + (() if fast else ('REX_LR_DEAD',)):
        if '#define ' + macro not in pch and '#define ' + macro + '(' not in pch:
            sys.exit('post_codegen_switch: the pch has no %s after the passes' % macro)
    with open(stamp_path, 'w', encoding='utf-8') as f:
        json.dump({'scripts': want['scripts'], 'tree': tree_state(a.gen), 'hooks': hooks}, f)
    print('post_codegen_switch: done (%s)' % ', '.join(passes))


if __name__ == '__main__':
    main()
