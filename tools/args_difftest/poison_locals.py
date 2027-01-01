"""args_difftest: in a tree generated with args_in_registers_poison, also marks the caller's own copies after a direct
call. The generator fills with a marker the ctx registers a direct call leaves undefined (ME_AFTER_POISON), but the
caller's C++ locals keep the value they had before it; here every one of them the caller holds in a local gets the
marker too, so whatever reads one shows.   python poison_locals.py DIR"""
import pathlib, re, sys
NAMES = [f'r{i}' for i in range(3, 11)] + [f'f{i}' for i in range(1, 14)] + ['r0', 'r11', 'r12', 'f0']
MASK = re.compile(r'^(\s*)ME_AFTER_POISON\(0x([0-9A-F]+)\);$')
total = 0
for p in sorted(pathlib.Path(sys.argv[1]).glob('fnxf_xiii_recomp.*.cpp')):
    lines = [x for x in p.read_text(encoding='utf8').split('\n') if 'ME_LOCAL_POISON' not in x]
    heads = [k for k, x in enumerate(lines) if x.startswith(('DEFINE_REX_FUNC(', 'extern "C" ')) and x.endswith('{')] + [len(lines)]
    out = lines[:heads[0]]
    for a, b in zip(heads, heads[1:]):
        decl = {m.group(1) for x in lines[a:b] if (m := re.match(r'\s*PPCRegister (\w+)\{\};$', x))}
        for x in lines[a:b]:
            if (m := MASK.match(x)):
                mask = int(m.group(2), 16)
                regs = [n for q, n in enumerate(NAMES) if mask >> q & 1 and n in decl]
                if regs:
                    out.append(f'{m.group(1)}ME_LOCAL_POISON({", ".join(regs)});')
                    total += len(regs)
            out.append(x)
    p.write_text('\n'.join(out), encoding='utf8', newline='\n')
print(total, 'locals marked')
