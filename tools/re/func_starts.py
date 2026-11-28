#!/usr/bin/env python3
"""Find true function starts in a range (read-only, addresses only) — v3.

The call-target heuristic mistakes branch labels for function entries
(e.g. 0x18c1e7 is a loop head, not a function). This tool forward-
decodes [START, START+LEN) and reports every address that looks like a
real entry: the instruction after a `ret`/`int3` run (or file padding)
whose first bytes are a prologue (optional endbr64, then
push rbp/rbx/r12-r15/rdi/rsi, sub rsp / mov rbp,rsp). Flags which
candidates are also call targets (called = almost certainly real).

Also emits diagnostics (decoded/ret/target counts) so an empty result
is distinguishable from a decode failure.

Reads the owner's own eboot.bin and emits ADDRESSES + bare mnemonics
ONLY. Refuses any other build.
"""
import argparse
import json
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'prepare'))
from link_modules import module  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402

SUPPORTED_SHA256 = 'd43b7b5db10b5808c06691b27ef0ce1b5d27da6b1e07d811db5bea125ceaed54'
MAXLEN = 0x4000

PUSH_REGS = ('rbp', 'rbx', 'r12', 'r13', 'r14', 'r15', 'rdi', 'rsi')


def is_prologue(insns, i):
    """Check insns[i..] for a prologue shape. Returns head string or None."""
    seq = []
    j = i
    # optional CET landing pad
    if j < len(insns) and insns[j][2] == 'endbr64':
        seq.append('endbr64')
        j += 1
    if j >= len(insns):
        return None
    a, sz, mn, op = insns[j]
    if mn == 'push' and any(r in op.split(',')[0] for r in PUSH_REGS):
        seq.append('push')
        for k in range(j + 1, min(j + 3, len(insns))):
            seq.append(insns[k][2])
        return '+'.join(seq)
    if mn in ('sub', 'mov') and 'rsp' in op:
        seq.append(mn)
        for k in range(j + 1, min(j + 3, len(insns))):
            seq.append(insns[k][2])
        return '+'.join(seq)
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=pathlib.Path,
                        help='folder containing the owned eboot.bin (CUSA01593 01.02)')
    parser.add_argument('--range', required=True,
                        help='START[,LEN] in hex, e.g. 0x189000,0x4000')
    parser.add_argument('--out', type=pathlib.Path, required=True)
    parser.add_argument('--list-targets', action='store_true',
                        help='also list every call/jmp target in range with '
                             'its first-3-mnemonic head (to spot entries '
                             'with atypical prologues)')
    args = parser.parse_args()
    parts = args.range.split(',')
    start = int(parts[0].strip(), 16)
    length = int(parts[1].strip(), 16) if len(parts) > 1 else 0x2000
    if length > MAXLEN or length <= 0:
        parser.error(f'length must be 1..{MAXLEN:#x}')
    m = module(args.game / 'eboot.bin')
    if m['sha256'] != SUPPORTED_SHA256:
        parser.error('unsupported eboot identity; do not scan another revision')

    elf = m['elf']
    segs = [(seg['vaddr'], elf[seg['offset']:seg['offset'] + seg['filesz']])
            for seg in m['ph'] if seg['type'] == 1 and seg['flags'] & 1]
    blob = None
    for vaddr, data in segs:
        if vaddr <= start < vaddr + len(data):
            blob = (vaddr, data)
            break
    if blob is None:
        parser.error('range start not in an executable segment')
    base, data = blob
    avail = len(data) - (start - base)
    if length > avail:
        print(f'note: truncated to segment end ({avail:#x} bytes)')
        length = avail
    code = data[start - base:start - base + length]

    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.skipdata = True
    insns = [(i.address, i.size, i.mnemonic, i.op_str)
             for i in md.disasm(code, start, count=0)
             if i.mnemonic != '.byte']
    targets = set()
    call_targets = set()
    jmp_targets = set()
    for a, sz, mn, op in insns:
        op = op.strip()
        if mn == 'call' and re.fullmatch(r'0x[0-9a-f]+', op):
            targets.add(int(op, 16))
            call_targets.add(int(op, 16))
        elif mn == 'jmp' and re.fullmatch(r'0x[0-9a-f]+', op):
            targets.add(int(op, 16))
            jmp_targets.add(int(op, 16))
        elif mn in ('je', 'jne', 'ja', 'jae', 'jb', 'jbe', 'jg', 'jge',
                    'jl', 'jle', 'jo', 'jno', 'js', 'jns', 'jp', 'jnp',
                    'jecxz', 'jrcxz', 'loop', 'loope', 'loopne'):
            if re.fullmatch(r'0x[0-9a-f]+', op):
                targets.add(int(op, 16))
                jmp_targets.add(int(op, 16))

    ret_addrs = [a for a, sz, mn, op in insns if mn in ('ret', 'int3')]
    cands = []
    for i, (a, sz, mn, op) in enumerate(insns):
        if i == 0:
            after_sep = True
        else:
            after_sep = insns[i - 1][2] in ('ret', 'int3')
        if not after_sep:
            continue
        head = is_prologue(insns, i)
        if head:
            cands.append({'addr': hex(a), 'called': a in targets,
                          'head': head})
    by_addr = {a: idx for idx, (a, sz, mn, op) in enumerate(insns)}

    def head_at(t):
        idx = by_addr.get(t)
        if idx is None:
            return 'outside-range'
        return '+'.join(insns[k][2]
                        for k in range(idx, min(idx + 3, len(insns))))

    call_list = [{'addr': hex(t), 'head': head_at(t)}
                 for t in sorted(call_targets) if start <= t < start + length]
    jmp_list = [{'addr': hex(t), 'head': head_at(t)}
                for t in sorted(jmp_targets) if start <= t < start + length]
    args.out.write_text(json.dumps(
        {'schema': 3, 'range': [hex(start), hex(start + length)],
         'decoded': len(insns), 'separators': len(ret_addrs),
         'targets': len(targets), 'candidates': cands,
         'call_targets': call_list if args.list_targets else 'n/a',
         'jmp_targets': jmp_list if args.list_targets else 'n/a'},
        indent=2) + '\n', encoding='utf-8')
    print(f'decoded={len(insns)} separators(ret/int3)={len(ret_addrs)} '
          f'targets={len(targets)} candidates={len(cands)}')
    for c in cands:
        print(f"  {c['addr']} called={c['called']} [{c['head']}]")
    if args.list_targets:
        print(f'-- call targets in range ({len(call_list)}):')
        for e in call_list:
            print(f"  {e['addr']} [{e['head']}]")
        print(f'-- jmp targets in range ({len(jmp_list)}):')
        for e in jmp_list:
            print(f"  {e['addr']} [{e['head']}]")


if __name__ == '__main__':
    main()
