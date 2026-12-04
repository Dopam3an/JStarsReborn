#!/usr/bin/env python3
"""Jump-table (switch offset table) detector (read-only).

Linear disassembly turns a compiler switch table (signed 32-bit offsets
relative to the table base, glued right after the function code) into
phantom instructions: FF-group bytes decode as inc/dec [mem], and every
S1/S2/S3 scan built on top inherits the garbage (e.g. the 0x18cf2c table
posed as six "dec [rdi-0x14]", the 0x5bc54 area as "S1=9").

This tool finds those tables directly from the bytes: it scans a bounded
guest range for runs of >= --min consecutive 4-byte-aligned int32 slots
whose (run_start + value) all land inside an executable segment, and
reports each run with its entry targets. Feed the reported ranges to
step_finder.py --skip so the re-scan only sees real code.

Usage:
    python tables.py <game> --range 0x18cf00,0x100 --out tables_pool.json

Reads the owner's own eboot.bin. Refuses any other build. Needs capstone
only for nothing at all: pure byte analysis, no disassembly.
"""
import argparse
import json
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'prepare'))
from link_modules import module  # noqa: E402

SUPPORTED_SHA256 = 'd43b7b5db10b5808c06691b27ef0ce1b5d27da6b1e07d811db5bea125ceaed54'
MAXLEN = 0x10000


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=pathlib.Path,
                        help='folder containing the owned eboot.bin (CUSA01593 01.02)')
    parser.add_argument('--range', default='0x18cf00,0x100',
                        help='START,LEN in hex to scan (default the pool tail)')
    parser.add_argument('--min', type=int, default=3,
                        help='minimum consecutive int32 entries for a table')
    parser.add_argument('--out', type=pathlib.Path, required=True)
    args = parser.parse_args()
    a, _, ln = args.range.partition(',')
    start, length = int(a.strip(), 16), int(ln.strip(), 16)
    if not 0 < length <= MAXLEN:
        parser.error(f'length must be 1..{MAXLEN:#x}')
    m = module(args.game / 'eboot.bin')
    if m['sha256'] != SUPPORTED_SHA256:
        parser.error('unsupported eboot identity; do not scan another revision')
    elf = m['elf']
    loads = [(s['vaddr'], bytes(elf[s['offset']:s['offset'] + s['filesz']]))
             for s in m['ph'] if s['type'] == 1]
    exec_ranges = [(s['vaddr'], s['vaddr'] + s['filesz']) for s in m['ph']
                   if s['type'] == 1 and s['flags'] & 1]

    def is_code(addr):
        return any(lo <= addr < hi for lo, hi in exec_ranges)

    def read_at(addr, n):
        for base, data in loads:
            if base <= addr and addr + n <= base + len(data):
                return data[addr - base:addr - base + n]
        return None

    def i32(addr):
        raw = read_at(addr, 4)
        return struct.unpack('<i', raw)[0] if raw else None

    tables = []
    a = start - (start % 4)  # align down; tables are 4-byte aligned
    end = start + length
    while a + 4 <= end:
        v = i32(a)
        if v is None or not is_code(a + v):
            a += 4
            continue
        # candidate run with base = run start
        run = []
        s = a
        while s + 4 <= end:
            w = i32(s)
            if w is None or not is_code(a + w):
                break
            run.append((s, w, a + w))
            s += 4
        if len(run) >= args.min:
            trailing = None
            if run[-1][1] == 0x00401F0F:
                # first dword of the padding nop right after the table
                # (0F 1F 40 00); only looks like an entry when base+0x401f0f
                # happens to land in an executable segment
                trailing = run[-1][0] + 4
                run = run[:-1]
            if len(run) < args.min:
                a += 4
                continue
            entry = {'start': hex(a), 'count': len(run),
                     'mode': 'base-relative',
                     'entries': [{'addr': hex(s), 'value': hex(w & 0xffffffff),
                                  'target': hex(t)} for s, w, t in run]}
            if trailing is not None:
                entry['trailing_nop'] = hex(trailing)
            tables.append(entry)
            a = s
        else:
            # fallback: each entry relative to its own address
            run2 = []
            s = a
            while s + 4 <= end:
                w = i32(s)
                if w is None or not is_code(s + w):
                    break
                run2.append((s, w, s + w))
                s += 4
            if len(run2) >= args.min:
                tables.append({'start': hex(a), 'count': len(run2),
                               'mode': 'entry-relative',
                               'entries': [{'addr': hex(s),
                                            'value': hex(w & 0xffffffff),
                                            'target': hex(t)}
                                           for s, w, t in run2]})
                a = s
            else:
                a += 4
    args.out.write_text(json.dumps({'schema': 1, 'range': args.range,
                                    'tables': tables},
                                   indent=2) + '\n', encoding='utf-8')
    print(f'table scan {args.range}: {len(tables)} table(s); '
          f'no game bytes emitted')
    for t in tables:
        tg = sorted({e['target'] for e in t['entries']})
        print(f"  {t['start']} x{t['count']} ({t['mode']}) "
              f"-> {tg[0]}..{tg[-1]}")


if __name__ == '__main__':
    main()
