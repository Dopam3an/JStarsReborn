#!/usr/bin/env python3
"""Hunt for render-dimension IMMEDIATES co-occurring in one function (recon 2).

Render-target setup usually writes width/height/pitch as immediates
(e.g. `mov dword [rbx+0x..], 0x500`), not via float pool loads — which is
why dim_hunt.py only found angle/normalizer consumers. A function that uses
TWO OR MORE distinct dimension values (1280/720/960/540/640/360/1080/1920)
as immediates is a render-init candidate. Singletons are noise.

Reads the owner's own eboot.bin and emits ADDRESSES ONLY: no game code,
no game data, no disassembly text, no input paths. Refuses any other build.
"""
import argparse
import collections
import json
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'prepare'))
from link_modules import module  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402

SUPPORTED_SHA256 = 'd43b7b5db10b5808c06691b27ef0ce1b5d27da6b1e07d811db5bea125ceaed54'
DIMS = {0x168: '360', 0x21C: '540', 0x280: '640', 0x2D0: '720',
        0x3C0: '960', 0x500: '1280', 0x438: '1080', 0x780: '1920'}
HEX = re.compile(r'0x[0-9a-f]+')


def immediates(operands):
    """Hex numbers in the operand text, skipping a rip displacement."""
    nums = HEX.findall(operands)
    if '[rip' in operands and nums:
        nums = nums[1:]
    return [int(n, 16) for n in nums if int(n, 16) in DIMS]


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
    call_targets = set()
    hits = []
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.skipdata = True
    for seg in segments:
        if not seg['flags'] & 1:
            continue
        data = elf[seg['offset']:seg['offset'] + seg['filesz']]
        for address, size, mnemonic, operands in md.disasm_lite(data, seg['vaddr']):
            if mnemonic == '.byte':
                continue
            if mnemonic in ('call', 'jmp') and re.fullmatch(r'0x[0-9a-f]+', operands):
                call_targets.add(int(operands, 16))
            for v in immediates(operands):
                hits.append({'site': hex(address), 'operation': mnemonic,
                             'value': DIMS[v]})
    starts = sorted(call_targets)
    totals = collections.Counter(h['value'] for h in hits)

    by_function = collections.defaultdict(list)
    for h in hits:
        site = int(h['site'], 16)
        func = max([s for s in starts if s <= site], default=site)
        by_function[func].append(h)
    multi = [{'function': hex(func),
              'distinct': sorted({h['value'] for h in refs}, key=int),
              'references': sorted(refs, key=lambda r: r['site'])}
             for func, refs in by_function.items()
             if len({h['value'] for h in refs}) >= 2]
    multi.sort(key=lambda e: (-len(e['distinct']), -len(e['references'])))
    report = {'schema': 1, 'eboot_sha256': m['sha256'],
              'method': 'immediate operands in range {360,540,640,720,960,1080,'
                        '1280,1920}; functions using >=2 distinct values are '
                        'render-init candidates; singletons are noise',
              'immediate_totals': dict(totals),
              'candidate_functions': multi}
    args.out.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'dim-imm hunt: {len(hits)} dimension immediates, '
          f'{len(multi)} functions with >=2 distinct values; no game bytes emitted')
    print(f'  totals: {dict(totals)}')
    for e in multi[:15]:
        print(f"  function {e['function']}: distinct {e['distinct']} "
              f"({len(e['references'])} refs)")


if __name__ == '__main__':
    main()
