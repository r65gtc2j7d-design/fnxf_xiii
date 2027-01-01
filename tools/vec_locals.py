#!/usr/bin/env python3
"""perf/exact-cpu (2026-12-29): guest vector registers as C++ locals (a post-codegen pass, run last).

The generator keeps v0-v31 and v64-v127 in the PPCContext: the game's vector functions hand values to each other in any
of them, whatever the calling convention says, so a local of one function alone would change what the next one reads.
Every vector instruction therefore ends in a 16-byte store to ctx (two cycles of the A57's only store pipe each), dead
or not: the compiler cannot know that no caller reads the register.

This pass knows. It reads the C++ of the whole generated tree and computes, for each function and each of those registers:
  UE       may be read before it is written, by the function or anything it calls;
  MUST     written on every path to a return; MOD: may be written;
  LiveOut  read after a return by some caller, before being written again (through the caller's own returns too).
A call through a pointer, of an import or of a function our code may replace is every function whose address the game or
our sources take, at once: it may read what any of them reads (UE), it may write everything and must write nothing; and
what any code reads after such a call is live at the return of all of them. No calling convention is assumed. A register a
callee saves on the guest stack counts as read: guest memory stays the same byte for byte, garbage in dead stack
slots included.

Each function that names such a register then gets it as a local:
  REX_VL_DECL(v0)   PPCVRegister v0{};       at the top; REX_VL_IN(v0) with it when the caller's value may be read
  REX_VL_OUT(v0)    ctx.v0 = v0;             before a call that may read or may write it, and before a return after which
                                             it may be read; only where the local may differ from ctx
  REX_VL_IN(v0)     v0 = ctx.v0;             after a call that may have written it, when it is read later
All of it is added on lines that exist already, so no line number (and no PGO profile) moves.
-DREX_VEC_LOCALS_OFF makes each local a reference to its register and the copies nothing: the code as it was.

  python tools/vec_locals.py --gen app/generated/default --image out/default_image.bin [--check] [--masks FILE]
  python tools/vec_locals.py --gen app/generated/default --restore
--masks writes UE of a call out and LiveOut per function, for tools/args_difftest (what must be equal and what need not).
"""
import argparse
import collections
import glob
import os
import re
import struct
import sys
from concurrent.futures import ProcessPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TRACK = sum(1 << n for n in range(128) if n < 32 or n >= 64)  # v32-v63 are the generator's own locals already
V = re.compile(r'\bctx\.v(\d+)\b')
HEAD = re.compile(r'^(?:DEFINE_REX_FUNC\((\w+)\)|extern "C" \w+ __fast_(\w+)\(PPCContext& __restrict ctx, .*\)) \{$')
CALL = re.compile(r'\b(__imp__|__fast_)?([A-Za-z_]\w*)\(ctx, base[,)]')
FULL = re.compile(r'^simde_mm_store_(?:si128|ps)\((?:\(simde__m128i\*\))?ctx\.v(\d+)\.\w+, (.*)\);$')
WHOLE = re.compile(r'^ctx\.v(\d+) = ([^=].*);$')
# the only forms that count as nothing but a read; any other mention is taken for a read and a write
READ = re.compile(r'simde_mm_load_(?:si128|ps)\((?:\(simde__m128i\*\))?ctx\.v(\d+)\.\w+\)'
                  r'|\bctx\.v(\d+)\.\w+\[[^\][]*\](?!\s*(?:[-+|&^*/%]|<<|>>)?=(?!=))(?!\s*(?:\+\+|--))')
LABEL = re.compile(r'^(loc_[0-9A-F]+):$')
GOTO = re.compile(r'^goto (loc_[0-9A-F]+);$')
IFGOTO = re.compile(r'^if \(.*\) goto (loc_[0-9A-F]+);$')
RET = re.compile(r'^return\b[^;]*;$')
IFRET = re.compile(r'^if \(.*\) return\b[^;]*;$')
CASE = re.compile(r'^(?:case -?\d+|default):$')
STOP = re.compile(r'^(?:__builtin_trap\(\)|REX_FATAL\(|ppc_longjmp\()')
HELPER = re.compile(r'^__(?:save|rest)vmx_\d+$')
MACROS = '''
// vec_locals.py: guest vector registers as locals (-DREX_VEC_LOCALS_OFF: references to ctx, the code as it was)
#ifdef REX_VEC_LOCALS_OFF
#define REX_VL_DECL(r) [[maybe_unused]] PPCVRegister& r = ctx.r;
#define REX_VL_IN(r)
#define REX_VL_OUT(r)
#else
#define REX_VL_DECL(r) [[maybe_unused]] PPCVRegister r{};
#define REX_VL_IN(r) r = ctx.r;
#define REX_VL_OUT(r) ctx.r = r;
#endif
// vec_locals.py end
'''


def bits(m):
    while m:
        b = m & -m
        yield b.bit_length() - 1
        m ^= b


def refs(s):
    m = 0
    for n in V.findall(s):
        m |= 1 << int(n)
    return m & TRACK


def masks(s):
    """(read, written whole, maybe written) of one statement."""
    m = FULL.match(s) or WHOLE.match(s)
    full = 0
    if m:
        full = 1 << int(m.group(1))
        s = m.group(2)
    use = refs(s)
    left = refs(READ.sub('', s))
    return use, full & TRACK, left


class Func:
    __slots__ = ('name', 'path', 'at', 'end', 'nodes', 'calls', 'vec', 'why')


def parse(name, path, at, lines):
    """The function's statements as nodes [use, full, part, call, succ, exit, line]; call: None, '?' or a name."""
    f = Func()
    f.name, f.path, f.at, f.end, f.why = name, path, at, at + len(lines), ''
    nodes, labels, opens, jumps, vec = [], {}, [], [], 0
    calls = set()
    for i, raw in enumerate(lines):
        s = raw.strip()
        if not s or s.startswith('//'):
            continue
        k = s.find(' // ')
        if k > 0:
            s = s[:k].rstrip()
        node = [0, 0, 0, None, [], False, i]
        n = len(nodes)
        nxt = [n + 1]
        m = None
        if 'setjmp' in s or 'longjmp' in s:
            f.why = 'setjmp'
        if s[-1] == ':' and (m := LABEL.match(s)):
            labels[m.group(1)] = n
        elif s[-1] == ':' and CASE.match(s):
            for o in reversed(opens):
                if o[0] == 'switch':
                    nodes[o[1]][4].append(n)
                    break
            else:
                f.why = 'case'
        elif m := GOTO.match(s):
            jumps.append((n, m.group(1)))
            nxt = []
        elif m := IFGOTO.match(s):
            jumps.append((n, m.group(1)))
        elif RET.match(s):
            node[5] = True
            nxt = []
        elif IFRET.match(s):
            node[5] = True
        elif STOP.match(s):
            nxt = []
        elif s == '}':
            if not opens:
                f.why = 'brace'
                break
            kind, o = opens.pop()
            if kind != 'block':
                nodes[o][4].append(n)
        elif s[-1] == '{':
            if s == '{' or s.startswith('for ('):
                opens.append(('block', n))
                if s != '{':
                    f.why = 'for'
            elif s.startswith('if ('):
                opens.append(('if', n))
            elif s.startswith('switch ('):
                opens.append(('switch', n))
                nxt = []
            else:
                f.why = 'open'
        elif re.search(r'\b(?:goto|return|break|continue|else|while|do)\b', s):
            f.why = 'flow ' + s[:40]
        if 'REX_CALL_INDIRECT_FUNC(' in s:
            node[3] = '?'
        elif 'ctx, base' in s and 'ppc_trap(' not in s:
            found = CALL.findall(s)
            if len(found) != 1:
                f.why = 'call ' + s[:40]
            else:
                pre, callee = found[0]
                known = pre or HELPER.match(callee) or re.match(r'^__(?:save|rest)(?:gprlr|fpr)_\d+$', callee)
                node[3] = callee if known else '?' + callee
            if s.startswith('if'):
                f.why = 'conditional call'
        if 'ctx.v' in s:
            node[0], node[1], node[2] = masks(s)
            if node[3] and node[0] | node[1] | node[2]:
                f.why = 'call with a register'
            if (s[-1] == '{' or IFGOTO.match(s) or IFRET.match(s)) and node[1] | node[2]:
                f.why = 'jump with a write'
            vec |= node[0] | node[1] | node[2]
        elif re.search(r'\bctx\b(?!\.)', s) and node[3] is None and 'ppc_trap(' not in s:
            f.why = 'ctx in ' + s[:40]
        if node[3]:
            calls.add(node[3])
        node[4] += nxt
        nodes.append(node)
    end = len(nodes)
    nodes.append([0, 0, 0, None, [], True, -1])  # falls off the end
    for n, target in jumps:
        if target in labels:
            nodes[n][4].append(labels[target])
        else:
            f.why = 'label'
    for node in nodes[:end]:
        node[4] = sorted(set(min(x, end) for x in node[4]))
    f.vec, f.calls = vec, calls
    f.nodes = compress(nodes)
    return f


def compress(nodes):
    """Without the statements that say nothing (a chain of plain nodes becomes one)."""
    n = len(nodes)
    keep = [bool(x[0] | x[1] | x[2]) or x[3] is not None or x[5] or i == 0 or len(x[4]) != 1 for i, x in enumerate(nodes)]
    to = list(range(n))

    def follow(i):
        path = []
        while not keep[i] and to[i] == i:
            path.append(i)
            i = nodes[i][4][0]
            if i in path:  # an empty loop
                keep[i] = True
                break
        t = to[i]
        for p in path:
            if not keep[p]:
                to[p] = t
        return t

    for i in range(n):
        if not keep[i]:
            follow(i)
    new = {}
    for i in range(n):
        if keep[i]:
            new[i] = len(new)
    out = []
    for i in range(n):
        if keep[i]:
            x = nodes[i]
            out.append([x[0], x[1], x[2], x[3], sorted({new[follow(s)] for s in x[4]}), x[5], x[6]])
    return out


def scan(path):
    """One file: its functions, and the code addresses its code forms (lis + addi / ori)."""
    funcs, formed = [], set()
    lines = open(path, encoding='utf-8').read().split('\n')
    lis = re.compile(r'^\t// lis (r\d+),(-?\d+)$')
    low = re.compile(r'^\t// (addi|ori|addic) (r\d+),(r\d+),(-?\d+)$')
    i, n = 0, len(lines)
    while i < n:
        m = HEAD.match(lines[i]) if lines[i][:1] in ('D', 'e') else None
        if not m:
            i += 1
            continue
        j = i + 1
        his = collections.defaultdict(set)
        while lines[j] != '}':
            x = lines[j]
            if x.startswith('\t// '):
                if x.startswith('\t// lis '):
                    if h := lis.match(x):
                        his[h.group(1)].add(int(h.group(2)) & 0xFFFF)
                elif his and x.startswith(('\t// addi', '\t// ori ')) and (h := low.match(x)) and h.group(3) in his:
                    v = int(h.group(4))
                    for hi in his[h.group(3)]:
                        formed.add(((hi << 16) | (v & 0xFFFF)) if h.group(1) == 'ori' else ((hi << 16) + v) & 0xFFFFFFFF)
            j += 1
        name = m.group(1) or m.group(2)
        body = lines[i + 1:j]
        wrapper = m.group(1) and any('__fast_%s(ctx, base' % name in x for x in body)
        if not wrapper:
            funcs.append(parse(name, path, i, body))
        i = j + 1
    return funcs, formed


# --- which functions may be called by something this pass does not see -------------------------------------------------
def named_in_sources():
    found = set()
    roots = [os.path.join(ROOT, 'app', 'src'), os.path.join(ROOT, 'sdk', 'src'), os.path.join(ROOT, 'sdk', 'include'),
             os.path.join(ROOT, 'app', 'CMakeLists.txt')] + glob.glob(os.path.join(ROOT, 'app', '*.toml'))
    for root in roots:
        paths = [root] if os.path.isfile(root) else [os.path.join(d, f) for d, _, fs in os.walk(root) for f in fs]
        for p in paths:
            if p.endswith(('.cpp', '.cc', '.c', '.h', '.hpp', '.inc', '.toml', '.txt')) and os.path.isfile(p):
                text = open(p, encoding='utf-8', errors='replace').read()
                found |= {int(x, 16) for x in re.findall(r'(?<![0-9A-Fa-f])(82[0-9A-Fa-f]{6})(?![0-9A-Fa-f])', text)}
                found |= set(re.findall(r'\b(?:__imp__)?((?:rex_|me)[A-Za-z_]\w*)\b', text))
    return found


def data_words(gen, image):
    pch = open(glob.glob(os.path.join(gen, '*_pch.h'))[0], encoding='utf-8').read()

    def value(name):
        return int(re.search(r'#define %s (0x[0-9A-Fa-f]+)' % name, pch).group(1), 16)
    base, code = value('REX_IMAGE_BASE'), value('REX_CODE_BASE')
    code -= base
    code_end = code + value('REX_CODE_SIZE')
    img = open(image, 'rb').read()
    pe = struct.unpack_from('<I', img, 0x3C)[0]
    count = struct.unpack_from('<H', img, pe + 6)[0]
    at = pe + 24 + struct.unpack_from('<H', img, pe + 20)[0]
    words = {struct.unpack_from('<I', img, pe + 40)[0] + base}  # the entry point
    for _ in range(count):
        size, va = struct.unpack_from('<II', img, at + 8)
        name = img[at:at + 8].rstrip(b'\0')
        at += 40
        lo, hi = va, min(va + size, len(img))
        if name == b'.pdata' or (lo >= code and hi <= code_end) or hi <= lo:
            continue
        words |= set(struct.unpack_from('>%dI' % ((hi - lo) // 4), img, lo))
    return words


# --- the analysis --------------------------------------------------------------------------------------------------------
class World:
    def __init__(self, funcs, taken):
        self.f = {f.name: f for f in funcs}
        self.taken = taken
        self.ue = dict.fromkeys(self.f, 0)
        self.mod = dict.fromkeys(self.f, 0)
        self.must = dict.fromkeys(self.f, TRACK)  # greatest fixed point
        self.out = dict.fromkeys(self.f, 0)
        self.any_ue = 0    # what a call out may read
        self.any_out = 0   # what is read after some call out
        self.callers = collections.defaultdict(set)
        for f in funcs:
            for c in f.calls:
                self.callers[c if c in self.f else '?'].add(f.name)

    def callee(self, c):
        """(may read, must write, may write) of a call."""
        if c in self.f:
            return self.ue[c], self.must[c], self.mod[c]
        return self.any_ue, 0, TRACK

    def solve(self, seeds, step, more):
        work, queued = collections.deque(seeds), set(seeds)
        while work:
            name = work.popleft()
            queued.discard(name)
            if step(self.f[name]):
                for x in more(name):
                    if x not in queued:
                        queued.add(x)
                        work.append(x)

    def summaries(self):
        def step(f):
            nodes, n = f.nodes, len(f.nodes)
            mod = 0
            eff = []
            for x in nodes:
                if x[3]:
                    u, d, m = self.callee(x[3])
                    eff.append((u, d))
                    mod |= m
                else:
                    eff.append((x[0] | x[2], x[1]))
                    mod |= x[1] | x[2]
            # forward: written on every path so far; use before that is UE
            state = [None] * n
            state[0] = 0
            work = [0]
            while work:
                i = work.pop()
                s = state[i] | eff[i][1]
                for t in nodes[i][4]:
                    new = s if state[t] is None else state[t] & s
                    if new != state[t]:
                        state[t] = new
                        work.append(t)
            ue, must = 0, TRACK
            for i in range(n):
                if state[i] is not None:
                    ue |= eff[i][0] & ~state[i]
                    if nodes[i][5]:
                        must &= state[i] | eff[i][1]
            ue |= self.ue[f.name]
            must &= self.must[f.name]
            mod |= self.mod[f.name]
            old = self.ue[f.name], self.must[f.name], self.mod[f.name]
            self.ue[f.name], self.must[f.name], self.mod[f.name] = ue, must, mod
            return old != (ue, must, mod)
        while True:
            self.solve(list(self.f), step, lambda name: self.callers.get(name, ()))
            u = 0
            for t in self.taken:
                u |= self.ue[t]
            if u == self.any_ue:
                return
            self.any_ue = u

    def live(self, f, boundary):
        """live-in per node, with `boundary` live at the returns."""
        nodes, n = f.nodes, len(f.nodes)
        eff = []
        for x in nodes:
            if x[3]:
                u, d, _ = self.callee(x[3])
                eff.append((u, ~d))
            else:
                eff.append((x[0] | x[2], ~x[1]))
        preds = [[] for _ in range(n)]
        for i, x in enumerate(nodes):
            for t in x[4]:
                preds[t].append(i)
        live = [0] * n
        after = [0] * n
        work, queued = list(range(n)), [True] * n
        while work:
            i = work.pop()
            queued[i] = False
            out = boundary if nodes[i][5] else 0
            for t in nodes[i][4]:
                out |= live[t]
            after[i] = out
            new = eff[i][0] | (out & eff[i][1])
            if new != live[i]:
                live[i] = new
                for p in preds[i]:
                    if not queued[p]:
                        queued[p] = True
                        work.append(p)
        return live, after

    def liveouts(self):
        while True:
            changed_any = [False]

            def step(f, out=self.out):
                b = out[f.name] | (self.any_out if f.name in self.taken else 0)
                _, after = self.live(f, b)
                dirty = set()
                for x, a in zip(f.nodes, after):
                    if x[3]:
                        if x[3] in self.f:
                            if a & ~out[x[3]]:
                                out[x[3]] |= a
                                dirty.add(x[3])
                        elif a & ~self.any_out:
                            self.any_out |= a
                            changed_any[0] = True
                f_dirty[f.name] = dirty
                return bool(dirty)
            f_dirty = {}
            self.solve(list(self.f), step, lambda name: f_dirty[name])
            if not changed_any[0]:
                break
        for t in self.taken:
            self.out[t] |= self.any_out


# --- the rewriting --------------------------------------------------------------------------------------------------------
def choose(w, f):
    """The registers worth a local: those the copies around calls do not cost more than the writes they save."""
    entry, edits = plan(w, f, f.vec)
    copies, writes = collections.Counter(), collections.Counter()
    for o, b in edits.values():
        for r in bits(o):
            copies[r] += 1
        for r in bits(b):
            copies[r] += BACK
    for r in bits(entry):
        copies[r] += ENTRY
    for x in f.nodes:
        if not x[3]:
            for r in bits(x[1] | x[2]):
                writes[r] += 1
    return sum(1 << r for r in bits(f.vec) if copies[r] < writes[r])


BACK = float(os.environ.get('VL_BACK', '1'))
ENTRY = float(os.environ.get('VL_ENTRY', '0'))


def plan(w, f, regs):
    """(entry loads, {line: (stores before, loads after)}) for these registers of f as locals."""
    nodes, n = f.nodes, len(f.nodes)
    live, after = w.live(f, w.out[f.name])
    entry = live[0] & regs
    # stores a call or a return needs; then forward: where the local may differ from ctx
    need, back, writes = [0] * n, [0] * n, [0] * n
    for i, x in enumerate(nodes):
        if x[3]:
            u, d, m = w.callee(x[3])
            need[i] = (u | (m & ~d & after[i])) & regs
            back[i] = m & after[i] & regs
        else:
            writes[i] = (x[1] | x[2]) & regs
        if x[5]:
            need[i] |= w.out[f.name] & regs
    state = [None] * n
    state[0] = 0
    work = [0]
    while work:
        i = work.pop()
        # the stores of a conditional return are made only when it returns: what follows it still has them to make
        s = (state[i] | writes[i]) & ~(0 if nodes[i][5] else need[i])
        if nodes[i][3]:
            s &= ~back[i]
        for t in nodes[i][4]:
            new = s if state[t] is None else state[t] | s
            if new != state[t]:
                state[t] = new
                work.append(t)
    edits = {}
    for i, x in enumerate(nodes):
        if state[i] is None:
            continue
        out = need[i] & (state[i] | writes[i])
        if out | back[i]:
            edits[x[6]] = (out, back[i])
    return entry, edits


def rewrite(f, lines, regs, entry, edits):
    """lines: the file's; changed in place."""
    top = f.at + 1
    if lines[top].strip() != 'REX_FUNC_PROLOGUE();':
        return False
    for i in range(f.at + 1, f.end + 1):
        s = lines[i]
        if 'ctx.v' in s and not s.lstrip().startswith('//'):
            lines[i] = V.sub(lambda m: 'v' + m.group(1) if regs >> int(m.group(1)) & 1 else m.group(0), s)
    for i, (out, back) in edits.items():
        o = ''.join('REX_VL_OUT(v%d) ' % b for b in bits(out))
        r = ''.join(' REX_VL_IN(v%d)' % b for b in bits(back))
        if i < 0:  # falls off the end
            lines[f.end] += ' ' + o.rstrip()
            continue
        i += f.at + 1
        s = lines[i]
        t = s.lstrip()
        tab = s[:len(s) - len(t)]
        if t.startswith('if ('):
            m = re.match(r'^(if \(.*\)) (return\b[^;]*;)(.*)$', t)
            lines[i] = '%s%s { %s%s }%s' % (tab, m.group(1), o, m.group(2), m.group(3))
        else:
            lines[i] = tab + o + t + r
    lines[top] += ''.join(' REX_VL_DECL(v%d)' % b for b in bits(regs)) + ''.join(' REX_VL_IN(v%d)' % b for b in bits(entry))
    return True


def restore_text(text):
    """The text before the pass."""
    if 'REX_VL_DECL' not in text:
        return text
    lines = text.split('\n')
    names = None
    for i, s in enumerate(lines):
        if s == '}':
            names = None
        elif 'REX_VL_DECL(' in s and s.lstrip().startswith('REX_FUNC_PROLOGUE();'):
            names = re.compile(r'(?<![\w.])(%s)\b' % '|'.join(re.findall(r'REX_VL_DECL\((v\d+)\)', s)))
            lines[i] = s[:s.index(' REX_VL_')]
        elif names and not s.lstrip().startswith('//'):
            if 'REX_VL_' in s:
                s = re.sub(r'^(\s*if \(.*\)) \{ (?:REX_VL_OUT\(v\d+\) )+(return\b[^;]*;) \}', r'\1 \2', s)
                s = re.sub(r'REX_VL_OUT\(v\d+\) (?=\S)', '', s)
                s = re.sub(r' REX_VL_(?:IN|OUT)\(v\d+\)', '', s)
            lines[i] = names.sub(r'ctx.\1', s)
    return '\n'.join(lines)


def restore_file(path):
    text = open(path, encoding='utf-8').read()
    new = restore_text(text)
    if new != text:
        open(path, 'w', encoding='utf-8', newline='\n').write(new)
        return 1
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--image')
    ap.add_argument('--check', action='store_true', help='count, write nothing')
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--masks')
    ap.add_argument('-j', type=int, default=min(6, os.cpu_count() or 1))
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp[._]*.cpp')))
    pch = glob.glob(os.path.join(a.gen, '*_pch.h'))[0]
    with ProcessPoolExecutor(a.j) as pool:
        if a.restore:
            n = sum(pool.map(restore_file, files, chunksize=4))
            text = open(pch, encoding='utf-8').read()
            new = text.replace(MACROS, '')
            if new != text:
                open(pch, 'w', encoding='utf-8', newline='\n').write(new)
            print('vec_locals: %d files as before the pass' % n)
            return
        if any('REX_VL_DECL(v' in open(p, encoding='utf-8').read() for p in files):
            sys.exit('vec_locals: the tree has had this pass: --restore first')
        funcs, formed = [], set()
        for fs, x in pool.map(scan, files, chunksize=4):
            funcs += fs
            formed |= x
    if not a.image or not os.path.isfile(a.image):
        sys.exit('vec_locals: no image of the game (REXGLUE_DUMP_IMAGE at code generation)')
    table = open(glob.glob(os.path.join(a.gen, '*_init.cpp'))[0], encoding='utf-8').read()
    address = {name: int(x, 16) for x, name in re.findall(r'\{ 0x([0-9A-F]{8}), (\w+) \}', table)}
    named, words = named_in_sources(), data_words(a.gen, a.image)
    direct = set()
    for f in funcs:
        direct |= {c for c in f.calls if c[0] != '?'}
    hookable = {c[1:] for f in funcs for c in f.calls if c[0] == '?' and len(c) > 1}
    taken = {f.name for f in funcs if f.name not in direct or f.name in hookable or f.name in named
             or address.get(f.name) in named or address.get(f.name) in words or address.get(f.name) in formed}
    w = World(funcs, taken)
    w.summaries()
    w.liveouts()
    vec = [f for f in funcs if f.vec]
    skipped = [f for f in vec if f.why or HELPER.match(f.name)]
    todo = [f for f in vec if not f.why and not HELPER.match(f.name)]
    names = lambda m: ' '.join('v%d' % b for b in bits(m))
    print('vec_locals: %d functions, %d callable from outside, %d name a register' % (len(funcs), len(taken), len(vec)))
    print('  a call out may read: %s\n  read after a call out: %s' % (names(w.any_ue), names(w.any_out)))
    if a.masks:
        line = lambda k, m: '%s %x %x\n' % (k, m & (1 << 64) - 1, m >> 64)
        with open(a.masks, 'w') as out:
            out.write(line('call', w.any_ue))
            out.writelines(line('%08X' % address[f.name], w.out[f.name]) for f in funcs if f.name in address)
    count = collections.Counter()
    by_file = collections.defaultdict(list)
    for f in todo:
        regs = choose(w, f)
        if not regs:
            count['functions with nothing to gain'] += 1
            continue
        entry, edits = plan(w, f, regs)
        count['functions'] += 1
        count['registers of %d' % sum(g.vec.bit_count() for g in todo)] += regs.bit_count()
        count['loaded at entry'] += entry.bit_count()
        for i, (o, b) in edits.items():
            count['stores'] += o.bit_count()
            count['loads after calls'] += b.bit_count()
        count['writes that were stores'] += sum(((x[1] | x[2]) & regs).bit_count() for x in f.nodes if not x[3])
        by_file[f.path].append((f, regs, entry, edits))
    print('  rewritten: %s' % ', '.join('%d %s' % (v, k) for k, v in count.items()))
    if skipped:
        print('  left alone: %s' % dict(collections.Counter(f.why or 'save helper' for f in skipped).most_common(12)))
    if a.check:
        return
    text = open(pch, encoding='utf-8').read()
    if MACROS not in text:
        open(pch, 'w', encoding='utf-8', newline='\n').write(text + MACROS)
    for path, jobs in by_file.items():
        text = open(path, encoding='utf-8').read()
        lines = text.split('\n')
        for job in jobs:
            if not rewrite(job[0], lines, *job[1:]):
                sys.exit('vec_locals: %s has no prologue line' % job[0].name)
        new = '\n'.join(lines)
        if restore_text(new) != text:
            sys.exit('vec_locals: %s could not be restored: nothing written there' % path)
        open(path, 'w', encoding='utf-8', newline='\n').write(new)


if __name__ == '__main__':
    main()
