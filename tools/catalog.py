#!/usr/bin/env python3
"""The function catalog for a game executable, with pcrecomp's own disasm32.

Hellbender is C and C++ (MFC 4, with RTTI): rtti.py's vtable slots, and the
data's pointers to just past inter-function padding, seed disasm32's
recursive descent; no IDA. About a minute; skipped when the catalog exists.

    py -3 tools/catalog.py                    # game/HELLBEND.EXE -> work/hellbender.functions.json
    py -3 tools/catalog.py --force            # again
    py -3 tools/catalog.py --exe X --name N   # another executable
"""
import argparse
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PCR = os.environ.get('PCRECOMP', os.path.join(ROOT, '..', 'pcrecomp'))
WORK = os.path.join(ROOT, 'work')

# What MSVC 4 pads between functions with: lea ecx,[ecx] / lea esp,[esp] /
# lea ebx,[ebx] / lea esp,[esp+0] / mov eax,eax / int3 / nop, or the
# previous function's ret.
PADS = (b'\x8d\x49\x00', b'\x8d\xa4\x24\x00\x00\x00\x00', b'\x8d\x9b\x00\x00\x00\x00', b'\x8d\x64\x24\x00',
        b'\x8b\xc0', b'\xcc', b'\x90', b'\xc3')


def padded_pointers(exe):
    """Code addresses held in data that start right after padding.

    The CRT's static-constructor tables (__xc_a..__xc_z) and the MFC message
    maps hold the only reference to some functions. disasm32's data scan sees
    them, but its catalog can run the function before on through the padding
    and swallow them. A pointer in data that lands just past padding is a
    function start.
    """
    import pefile
    pe = pefile.PE(exe, fast_load=True)
    base, img = pe.OPTIONAL_HEADER.ImageBase, pe.get_memory_mapped_image()
    code = [(base + x.VirtualAddress, base + x.VirtualAddress + x.Misc_VirtualSize)
            for x in pe.sections if x.Characteristics & 0x20000000]
    out = set()
    for x in pe.sections:
        if x.Characteristics & 0x20000000:
            continue
        lo = x.VirtualAddress
        for o in range(lo, lo + min(x.SizeOfRawData, x.Misc_VirtualSize) - 3, 4):
            v = int.from_bytes(img[o:o + 4], 'little')
            if any(a <= v < b for a, b in code) and img[v - base - 8:v - base].endswith(PADS):
                out.add(v)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', default=os.path.join(ROOT, 'game', 'HELLBEND.EXE'))
    ap.add_argument('--name', default='hellbender')
    ap.add_argument('--force', action='store_true')
    a = ap.parse_args()
    disasm = os.path.join(PCR, 'tools', 'disasm', 'disasm32.py')
    if not os.path.exists(disasm):
        sys.exit('no pcrecomp at %s (clone it beside this folder, or set PCRECOMP)' % PCR)
    if not os.path.exists(a.exe):
        sys.exit('no %s (game/ is your Hellbender folder: README, Getting Started)' % a.exe)
    cat = os.path.join(WORK, a.name + '.functions.json')
    if os.path.exists(cat) and not a.force:
        print('catalog already there (--force redoes it)')
        return 0
    os.makedirs(WORK, exist_ok=True)
    logp = os.path.join(WORK, a.name + '.catalog.log')
    rtti = os.path.join(PCR, 'tools', 'cpp', 'rtti.py')
    seeds = os.path.join(WORK, a.name + '.seeds.json')
    with open(logp, 'w') as log:
        # The RTTI vtables' slots as seeds: a method only ever called through
        # its vtable has no direct call for the descent to follow.
        if subprocess.run([sys.executable, rtti, a.exe, '-o', os.path.join(WORK, a.name + '.rtti.json'), '--seeds', seeds],
                          stdout=log, stderr=subprocess.STDOUT).returncode:
            print('rtti.py failed, see %s' % logp)
            return 1
        both = os.path.join(WORK, a.name + '.seeds_all.json')
        rs = json.load(open(seeds)) if os.path.exists(seeds) else []
        ps = padded_pointers(a.exe)
        print('[catalog] %d RTTI seeds, %d padded data pointers' % (len(rs), len(ps)), file=log, flush=True)
        json.dump(rs + sorted(ps), open(both, 'w'))
        if subprocess.run([sys.executable, disasm, a.exe, '-o', cat, '--seed-functions', both],
                          stdout=log, stderr=subprocess.STDOUT).returncode:
            print('disasm32 failed, see %s' % logp)
            return 1
    for line in open(logp):
        if 'Functions:' in line or 'coverage' in line or line.startswith('[catalog]'):
            print(line.strip())
    return 0


if __name__ == '__main__':
    sys.exit(main())
