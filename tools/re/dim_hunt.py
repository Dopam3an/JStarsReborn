#!/usr/bin/env python3
"""Hunt for render-dimension constants (read-only feasibility recon).

If the game builds its 1280x720 render targets (or any scaled variant) from
literal constants, they live in .rodata as int32 (1280/720/960/540/640/360)
or float32 (1280.0/720.0/...) and are consumed via rip-relative loads from a
small set of render-init functions. That shape means a resolution patch is a
weekend project. If instead the hits scatter over hundreds of unrelated
functions (coincidental small ints), it is an odyssey: park it with data.

Reads the owner's own eboot.bin and emits ADDRESSES ONLY: no game code,
no game data, no disassembly text, no input paths. Refuses any other build.
"""
import argparse
import collections
import json
import pathlib
import re
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'prepare'))
from link_modules import module  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402

SUPPORTED_SHA256 = 'd43b7b5db10b5808c06691b27ef0ce1b5d27da6b1e07d811db5bea125ceaed54'
# Same never-patch cluster as the float hunts (threshold loops, not clocks).
DATA_RANGE = (0xCBE82, 0xCC295)
WANTED = {}
for _v in (1280, 720, 960, 540, 640, 360, 1920, 1080):
    WANTED[struct.pack('<i', _v)] = f'dim {_v} (i32)'
for _v in (1280.0, 720.0, 960.0, 540.0, 640.0, 360.0):
    WANTED[struct.pack('<f', _v)] = f'dim {_v} (f32)'
RIP = re.compile(r'\[rip(?: ([+-]) (0x[0-9a-f]+|[0-9]+))?\]')


def rip_target(address, size, operands):
    match = RIP.search(operands)
    if not match:
        return None
    displacement = int(match[2], 0) if match[2] else 0
    return address + size + (-displacement if match[1] == '-' else displacement)


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=pathlib.Path,
                        help='folder containing the owned eboot.bin (CUSA01593 01.02)')
    parser.add_argument('--out', type=pathlib.Path, required=True)
    args = parser.parse_args()
    m = module(args.game / 'eboot.bin')
    if m['sha256'] != SUPPORTED_SHA256:
        parser.error('unsupported eboot identity; do not hunt another revision')
    if any(m['ph'][i]['type'] == 1 for i in m['missing']):
        parser.error('Input has unavailable SELF segments; use a complete decrypted dump')

    elf = m['elf']
    segments = [p for p in m['ph'] if p['type'] == 1]
    constants = {}
    for seg in segments:
        data = elf[seg['offset']:seg['offset'] + seg['filesz']]
        for needle, label in WANTED.items():
            pos = data.find(needle)
            while pos >= 0:
                address = seg['vaddr'] + pos
                if address % 4 == 0 \
                        and not (DATA_RANGE[0] <= address <= DATA_RANGE[1]):
                    constants[address] = label
                pos = data.find(needle, pos + 1)

    references = collections.defaultdict(list)
    call_targets = set()
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.skipdata = True
    for seg in segments:
        if not seg['flags'] & 1:
            continue
        data = elf[seg['offset']:seg['offset'] + seg['filesz']]
        for address, size, mnemonic, operands in md.disasm_lite(data, seg['vaddr']):
            if mnemonic == '.byte':
                continue
            target = rip_target(address, size, operands)
            if target in constants:
                references[target].append({'site': hex(address), 'operation': mnemonic})
            if mnemonic in ('call', 'jmp') and re.fullmatch(r'0x[0-9a-f]+', operands):
                call_targets.add(int(operands, 16))
    starts = sorted(call_targets)

    by_function = collections.defaultdict(list)
    for addr, refs in sorted(references.items()):
        for ref in refs:
            site = int(ref['site'], 16)
            func = max([s for s in starts if s <= site], default=site)
            by_function[func].append({'site': ref['site'], 'operation': ref['operation'],
                                      'constant': hex(addr), 'kind': constants[addr]})
    suspects = [{'function': hex(func), 'references': sorted(refs, key=lambda r: r['site'])}
                for func, refs in sorted(by_function.items(),
                                         key=lambda kv: (-len(kv[1]), kv[0]))]
    report = {'schema': 1, 'eboot_sha256': m['sha256'],
              'method': 'linear decode candidates; a handful of functions with '
                        'several dimension refs = patchable render init; hundreds '
                        'of singletons = coincidences, park the idea',
              'excluded_data_range': [hex(DATA_RANGE[0]), hex(DATA_RANGE[1])],
              'remaining_referenced_constants': len(references),
              'suspect_functions': suspects}
    args.out.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'dim hunt: {len(references)} remaining referenced constants '
          f'in {len(suspects)} functions; no game bytes emitted')
    for s in suspects[:15]:
        kinds = sorted({r['kind'] for r in s['references']})
        print(f"  function {s['function']}: {len(s['references'])} references ({', '.join(kinds)})")


if __name__ == '__main__':
    main()
