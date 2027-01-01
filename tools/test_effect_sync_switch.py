#!/usr/bin/env python3
"""perf/exact-cpu: builds out/effect_sync_test/effect_sync_test.nro, the console run of tools/test_effect_sync.cpp."""
import os, subprocess
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = os.environ.get('DEVKITPRO', 'C:/devkitPro')
os.environ.setdefault('DEVKITPRO', D)
out = os.path.join(ROOT, 'out', 'effect_sync_test')
os.makedirs(out, exist_ok=True)
elf, nro = (os.path.join(out, 'effect_sync_test.' + x) for x in ('elf', 'nro'))
subprocess.run([D + '/devkitA64/bin/aarch64-none-elf-g++.exe', '-O2', '-std=c++20', '-D__SWITCH__', '-march=armv8-a+crc+crypto',
                '-mtune=cortex-a57', '-mtp=soft', '-fPIE', '-specs=' + D + '/libnx/switch.specs', '-I' + D + '/libnx/include',
                '-I' + os.path.join(ROOT, 'app', 'src', 'cpu'), os.path.join(ROOT, 'tools', 'test_effect_sync.cpp'),
                '-L' + D + '/libnx/lib', '-lnx', '-o', elf], check=True)
subprocess.run([D + '/tools/bin/elf2nro.exe', elf, nro], check=True)
print('made', nro)
