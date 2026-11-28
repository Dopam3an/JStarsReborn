#!/usr/bin/env python3
"""Find who references a guest address (read-only, addresses only).

0x18cef8 has no direct callers: it is invoked indirectly, so somewhere
the code takes its address (lea rip+off, movabs, vtable init). This tool
scans the executable segments for every instruction that references the
given target address(es) -- rip-relative or absolute immediate -- and
groups the hits by enclosing function. The referencing function is the
registrar/dispatcher (or vtable setup) that leads to the indirect call.

Reads the owner's own eboot.bin and emits ADDRESSES + bare mnemonics
ONLY (no operands, no bytes, no game data). Refuses any other build.
"""
import argparse
import bisect
import collections
import json
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'prepare'))
from link_modules import module  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402

SUPPORTED_SHA256 = 'd43b7b5db10b5808c06691b27ef0ce1b5d27da6b1e07d811db5bea125ceaed54'
RIP = re.compile(r'\[rip(?: ([+-]) (0x[0-9a-f]+|[0-9]+))?\]')


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=pathlib.Path,
                        help='folder containing the owned eboot.bin (CUSA01593 01.02)')
    parser.add_argument('--target', action='append', required=True,
                        help='guest address to find references to, e.g. '
                             '0x18cef8 (repeatable)')
    parser.add_argument('--out', type=pathlib.Path, required=True)
    args = parser.parse_args()
    targets = {int(t.strip(), 16) for t in args.target}
    m = module(args.game / 'eboot.bin')
    if m['sha256'] != SUPPORTED_SHA256:
        parser.error('unsupported eboot identity; do not scan another revision')

    elf = m['elf']
    segs = [(seg['vaddr'], elf[seg['offset']:seg['offset'] + seg['filesz']])
            for seg in m['ph'] if seg['type'] == 1 and seg['flags'] & 1]

    def new_cs():
        md = Cs(CS_ARCH_X86, CS_MODE_64)
        md.skipdata = True
        md.detail = False
        return md

    call_targets = set()
    for vaddr, data in segs:
        for a, _sz, mn, op in new_cs().disasm_lite(data, vaddr):
            if mn == '.byte':
                continue
            if mn in ('call', 'jmp') and re.fullmatch(r'0x[0-9a-f]+', op):
                call_targets.add(int(op, 16))
    starts = sorted(call_targets)

    hits = collections.defaultdict(list)
    for vaddr, data in segs:
        for a, sz, mn, op in new_cs().disasm_lite(data, vaddr):
            if mn == '.byte':
                continue
            ref = None
            mt = RIP.search(op)
            if mt:
                disp = int(mt.group(2), 0) if mt.group(2) else 0
                if mt.group(1) == '-':
                    disp = -disp
                if a + sz + disp in targets:
                    ref = a + sz + disp
            else:
                for tok in re.findall(r'0x[0-9a-f]+', op):
                    if int(tok, 16) in targets and \
                            not (mn in ('call', 'jmp') and op.strip() == tok):
                        ref = int(tok, 16)
            if ref is not None:
                i = bisect.bisect_right(starts, a) - 1
                func = starts[i] if i >= 0 else a
                hits[ref].append({'site': hex(a), 'mnem': mn,
                                  'func': hex(func)})
    out = {hex(t): sorted(h, key=lambda r: r['site']) for t, h in sorted(hits.items())}
    args.out.write_text(json.dumps({'schema': 1, 'refs': out},
                                   indent=2) + '\n', encoding='utf-8')
    print(f'Reference scan: {len(out)}/{len(targets)} targets referenced; '
          'no game bytes emitted')
    for t, h in out.items():
        funcs = sorted({r['func'] for r in h})
        print(f'  {t}: {len(h)} refs in {len(funcs)} funcs: {", ".join(funcs)}')


if __name__ == '__main__':
    main()
