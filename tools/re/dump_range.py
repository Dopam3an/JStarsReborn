#!/usr/bin/env python3
"""Dump a small guest code range as readable disassembly (bounded).

For interactive analysis of one suspect (e.g. 0x18cef8): prints address,
bytes and full text of each instruction in [start, start+length), with
rip-relative/call/jump targets resolved as comments. Capped at 0x400
bytes per call: this is a bounded excerpt for analysis, not a dump.

Reads the owner's own eboot.bin. Refuses any other build.
"""
import argparse
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'prepare'))
from link_modules import module  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402

SUPPORTED_SHA256 = 'd43b7b5db10b5808c06691b27ef0ce1b5d27da6b1e07d811db5bea125ceaed54'
RIP = re.compile(r'\[rip(?: ([+-]) (0x[0-9a-f]+|[0-9]+))?\]')
MAXLEN = 0x400


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=pathlib.Path,
                        help='folder containing the owned eboot.bin (CUSA01593 01.02)')
    parser.add_argument('--range', required=False, default=None,
                        help='START[,LEN] in hex, e.g. 0x18cef8,0x300 '
                             '(default LEN 0x300, max 0x400)')
    parser.add_argument('--floats', type=str, default=None,
                        help='comma-separated hex addresses to print as '
                             'float32 values (rodata constants only)')
    parser.add_argument('--out', type=pathlib.Path, required=True)
    args = parser.parse_args()
    if args.floats is None and args.range is None:
        parser.error('need --range and/or --floats')
    parts = args.range.split(',') if args.range else None
    start = int(parts[0].strip(), 16) if parts else None
    length = int(parts[1].strip(), 16) if parts and len(parts) > 1 else 0x300
    if parts and (length > MAXLEN or length <= 0):
        parser.error(f'length must be 1..{MAXLEN:#x}')
    m = module(args.game / 'eboot.bin')
    if m['sha256'] != SUPPORTED_SHA256:
        parser.error('unsupported eboot identity; do not dump another revision')

    elf = m['elf']
    if args.floats and args.range is None:
        import struct as _st
        for fspec in args.floats.split(','):
            fa = int(fspec.strip(), 16)
            fseg = None
            for seg in m['ph']:
                if seg['type'] == 1 and seg['vaddr'] <= fa < seg['vaddr'] + seg['filesz']:
                    fseg = seg
                    break
            if fseg is None:
                print(f'  float {fa:#x}: address not in image')
                continue
            raw = elf[fseg['offset'] + fa - fseg['vaddr']:][:4]
            print(f'  float {fa:#x} = {_st.unpack("<f", raw)[0]!r}')
        args.out.write_text('(floats printed above)\n', encoding='utf-8')
        return

    blob = None
    for seg in m['ph']:
        if seg['type'] == 1 and seg['flags'] & 1 \
                and seg['vaddr'] <= start < seg['vaddr'] + seg['filesz']:
            blob = (seg['vaddr'],
                    elf[seg['offset']:seg['offset'] + seg['filesz']])
            break
    if blob is None:
        parser.error('range start not in an executable segment')
    base, data = blob
    if args.floats:
        import struct as _st
        for fspec in args.floats.split(','):
            fa = int(fspec.strip(), 16)
            fseg = None
            for seg in m['ph']:
                if seg['type'] == 1 and seg['vaddr'] <= fa < seg['vaddr'] + seg['filesz']:
                    fseg = seg
                    break
            if fseg is None:
                print(f'  float {fa:#x}: address not in image')
                continue
            raw = elf[fseg['offset'] + fa - fseg['vaddr']:][:4]
            print(f'  float {fa:#x} = {_st.unpack("<f", raw)[0]!r}')
        return
    code = data[start - base:start - base + length]

    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.skipdata = True
    lines = []
    for insn in md.disasm(code, start, count=0):
        a, sz, by, mn, op = (insn.address, insn.size, insn.bytes,
                             insn.mnemonic, insn.op_str)
        if mn == '.byte':
            lines.append(f'{a:#x}: {by.hex()}  .byte (data)')
            continue
        comment = ''
        mt = RIP.search(op)
        if mt:
            disp = int(mt.group(2), 0) if mt.group(2) else 0
            if mt.group(1) == '-':
                disp = -disp
            comment = f'  ; -> {a + sz + disp:#x}'
        elif mn in ('call', 'jmp', 'je', 'jne', 'ja', 'jae', 'jb', 'jbe',
                    'jg', 'jge', 'jl', 'jle', 'jo', 'jno', 'js', 'jns',
                    'jp', 'jnp', 'jecxz', 'jrcxz', 'loop'):
            mm = re.fullmatch(r'(0x[0-9a-f]+)', op.strip())
            if mm:
                comment = f'  ; -> {mm.group(1)}'
        lines.append(f'{a:#x}: {by.hex():<24} {mn:<10} {op}{comment}')
    args.out.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print(f'dumped {len(lines)} insns from {start:#x}; bounded excerpt, '
          'no game data emitted')


if __name__ == '__main__':
    main()
