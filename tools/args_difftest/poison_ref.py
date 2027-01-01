"""args_difftest: the reference tree with the marker where the poisoned tree has it.   python poison_ref.py REF POISONED OUT

REF is generated without args_in_registers, POISONED with it and args_in_registers_poison (after poison_locals.py); both
have the same calls in the same order in every function. OUT is REF with, after each call the option makes direct, the
marker in the registers it leaves undefined there. REF against OUT then checks the option's claims (nothing but a spill or
a call out reads one), and OUT against POISONED its rewriting (every defined register the same)."""
import pathlib, re, shutil, sys
ref, poi, out = map(pathlib.Path, sys.argv[1:4])
out.mkdir(exist_ok=True)
CALL = re.compile(r'(?:__fast_|__imp__)?(sub_[0-9A-F]{8})\(ctx, base')
HEAD = re.compile(r'^(?:DEFINE_REX_FUNC\((sub_[0-9A-F]{8})\)|extern "C" \w+ __fast_(sub_[0-9A-F]{8})\(.*\)) \{$')


def functions(lines):
    name, start = None, 0
    for i, x in enumerate(lines):
        if (m := HEAD.match(x)):
            name, start = m.group(1) or m.group(2), i
        elif x == '}' and name:
            yield name, start, i
            name = None


sites = {}
for p in poi.glob('fnxf_xiii_recomp.*.cpp'):
    L = p.read_text(encoding='utf8').split('\n')
    for name, a, b in functions(L):
        s = []
        for i in range(a + 1, b):
            if (m := CALL.search(L[i])):
                mask = 0
                for x in L[i + 1:i + 3]:
                    if (q := re.search(r'ME_AFTER_(?:CALL_)?POISON\(0x([0-9A-F]+)\)', x)):
                        mask = int(q.group(1), 16)
                    elif 'ME_LOCAL_POISON' not in x:
                        break
                s.append((m.group(1), mask))
        if name in sites and len(s) == 1 and s[0][0] == name:
            continue  # the old-ABI wrapper
        if name in sites and not (len(sites[name]) == 1 and sites[name][0][0] == name):
            sys.exit(f'{name} twice')
        sites[name] = s
n = bad = 0
for p in sorted(ref.iterdir()):
    if not re.match(r'fnxf_xiii_recomp\.\d+\.cpp$', p.name):
        shutil.copy2(p, out / p.name)
        continue
    L = p.read_text(encoding='utf8').split('\n')
    ins = {}
    for name, a, b in functions(L):
        c = [(i, CALL.search(L[i]).group(1)) for i in range(a + 1, b) if CALL.search(L[i])]
        s = sites.get(name, [])
        if [x[1] for x in c] != [x[0] for x in s]:
            bad += 1
            print('calls differ', name, len(c), len(s))
            continue
        for (i, _), (_, mask) in zip(c, s):
            if mask:
                ins[i] = mask
                n += 1
    (out / p.name).write_text('\n'.join(y for i, x in enumerate(L) for y in ((x, f'\tME_AFTER_POISON(0x{ins[i]:X});') if i in ins else (x,))), encoding='utf8', newline='\n')
print(n, 'calls marked,', bad, 'functions whose calls differ')
