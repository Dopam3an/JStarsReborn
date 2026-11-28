#!/usr/bin/env python3
"""Backward slice of rcx at the 0x222f5 crash (read-only).

The fast-path crash is always `add edx,[rcx+rax*4]` with rcx=0 at
eboot.bin+0x222f5, with identical registers/heap pointers across days and
configs: the structure was never filled in, not filled late. This tool
walks backward from the crash instruction to find what produces rcx:

  * the last writer of rcx (mov/lea/pop/call-clobber/...),
  * if it is a load, the {base, disp} field it reads (one more level is
    resolved for the base register as well),
  * any null-check on rcx between the writer and the crash
    (test/cmp + conditional jump: the condition that decides whether the
    producer ran),
  * the containing function (nearest call-target start, heuristic) and its
    static callers, plus every call made inside the window.

Reads the owner's own eboot.bin and emits ADDRESSES ONLY. Refuses any other
build. Needs capstone (same as the other tools/re scripts).

Usage:
  python tools/re/rcx_slice.py <game-folder> --out slice.json [--site 0x222f5]

The field address (when found) is the input for step 2 of the reviewer
plan: guard that page in a parked build and log the writer.
"""
import argparse
import bisect
import json
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'prepare'))
from link_modules import module  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402

SUPPORTED_SHA256 = 'd43b7b5db10b5808c06691b27ef0ce1b5d27da6b1e07d811db5bea125ceaed54'
WIN_LO = 0x600
WIN_HI = 0x200
MAX_CHAIN = 4

REG64 = ['rax', 'rcx', 'rdx', 'rbx', 'rsp', 'rbp', 'rsi', 'rdi',
         'r8', 'r9', 'r10', 'r11', 'r12', 'r13', 'r14', 'r15']


def new_cs():
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.skipdata = True
    md.detail = False
    return md


def reg_written(mn, op):
    """Destination register of this insn, or None. ecx->rcx noted."""
    m = re.match(r'^(mov|movzx|movsx|lea|xor|sub|add|and|or|shl|shr|sar|'
                 r'not|neg|inc|dec|pop|xchg|cmov\w+|bsr|bsf|lzcnt|tzcnt|bswap)\s+'
                 r'(r[a-z0-9]+|e[a-z]+)\b', mn + ' ' + op)
    if mn == 'pop':
        m2 = re.match(r'^pop\s+(r[a-z0-9]+|e[a-z]+)\b', mn + ' ' + op)
        if m2:
            return m2.group(1)
        return None
    if not m:
        return None
    return m.group(2) if mn != 'pop' else None


def norm_reg(r):
    if r is None:
        return None
    r = r.lower()
    if r in REG64:
        return r
    m = re.match(r'^e(ax|cx|dx|bx|sp|bp|si|di)$', r)
    if m:
        return {'ax': 'rax', 'cx': 'rcx', 'dx': 'rdx', 'bx': 'rbx',
                'sp': 'rsp', 'bp': 'rbp', 'si': 'rsi', 'di': 'rdi'}[m.group(1)]
    return r


def parse_mem_src(src):
    """'qword ptr [r12 + 0x38]' -> (base, disp). None if not a plain mem load."""
    m = re.search(r'\[\s*([a-z0-9]+)\s*(?:\+\s*(0x[0-9a-f]+|\d+))?\s*\]', src)
    if not m:
        return None
    base = norm_reg(m.group(1))
    disp = int(m.group(2), 0) if m.group(2) else 0
    if base not in REG64:
        return None
    return base, disp


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                      formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=pathlib.Path,
                        help='folder containing the owned eboot.bin (CUSA01593 01.02)')
    parser.add_argument('--site', type=str, default='0x222f5',
                        help='crash offset (default 0x222f5)')
    parser.add_argument('--out', type=pathlib.Path, required=True)
    args = parser.parse_args()
    site = int(args.site, 16)
    m = module(args.game / 'eboot.bin')
    if m['sha256'] != SUPPORTED_SHA256:
        parser.error('unsupported eboot identity; do not scan another revision')
    elf = m['elf']
    segs = [(seg['vaddr'], elf[seg['offset']:seg['offset'] + seg['filesz']])
            for seg in m['ph'] if seg['type'] == 1 and seg['flags'] & 1]

    call_targets = set()
    calls = []
    window = []
    for vaddr, data in segs:
        for a, sz, mn, op in new_cs().disasm_lite(data, vaddr):
            if mn == '.byte':
                continue
            if mn in ('call', 'jmp') and re.fullmatch(r'0x[0-9a-f]+', op):
                call_targets.add(int(op, 16))
            if mn == 'call' and re.fullmatch(r'0x[0-9a-f]+', op):
                calls.append((a, int(op, 16)))
            if site - WIN_LO <= a < site + WIN_HI:
                window.append((a, sz, mn, op))
    window.sort()
    starts = sorted(call_targets)
    i = bisect.bisect_right(starts, site) - 1
    func = starts[i] if i >= 0 else None
    callers = set()
    if func is not None:
        for caller_addr, t in calls:
            if t == func:
                j = bisect.bisect_right(starts, caller_addr) - 1
                callers.add(starts[j] if j >= 0 else caller_addr)

    crash = next((w for w in window if w[0] == site), None)
    chain = []
    null_checks = []
    field = None
    target = 'rcx'
    depth = 0
    idx = next((k for k, w in enumerate(window) if w[0] == site), len(window))
    prior = window[:idx]
    while depth < MAX_CHAIN:
        writer = None
        for a, sz, mn, op in reversed(prior):
            if mn == 'call':
                writer = (a, sz, mn, op, 'call clobbers rcx (System V)')
                break
            w = reg_written(mn, op)
            if w is not None and norm_reg(w) == target:
                writer = (a, sz, mn, op, None)
                break
        if writer is None:
            chain.append({'reg': target, 'writer': None,
                          'note': 'no writer inside the window'})
            break
        a, sz, mn, op, note = writer
        entry = {'reg': target, 'site': hex(a), 'insn': f'{mn} {op}'}
        if note:
            entry['note'] = note
            chain.append(entry)
            break
        src = op.split(',', 1)[1].strip() if ',' in op else ''
        entry['src'] = src
        mem = parse_mem_src(src)
        if mem is not None and mn in ('mov', 'movzx', 'movsx'):
            base, disp = mem
            entry['field'] = {'base': base, 'disp': hex(disp)}
            if field is None:
                field = {'base': base, 'disp': hex(disp),
                         'loaded_at': hex(a)}
            chain.append(entry)
            target, depth = base, depth + 1
            prior = [w for w in prior if w[0] < a]
            continue
        mreg = re.fullmatch(r'(r[a-z0-9]+|e[a-z]+)', src)
        if mreg and mn in ('mov', 'lea'):
            chain.append(entry)
            target, depth = norm_reg(mreg.group(1)), depth + 1
            prior = [w for w in prior if w[0] < a]
            continue
        if re.fullmatch(r'(0x[0-9a-f]+|\d+)', src) or \
                re.match(r'^(xor|sub)\s+r?cx\s*,\s*r?cx\s*$', mn + ' ' + op):
            entry['note'] = 'constant/zeroing (not a producer load)'
        chain.append(entry)
        break

    if chain and chain[0].get('site'):
        waddr = int(chain[0]['site'], 16)
        for a, sz, mn, op in window:
            if not (waddr < a < site):
                continue
            if re.match(r'^(test|cmp)\s+r?cx\b', mn + ' ' + op):
                nxt = [w for w in window if w[0] > a]
                jmp = nxt[0] if nxt else None
                null_checks.append({
                    'site': hex(a), 'insn': f'{mn} {op}',
                    'next': f"{jmp[2]} {jmp[3]} @ {hex(jmp[0])}" if jmp else None})

    calls_made = [{'site': hex(a), 'target': hex(t)} for a, t in calls
                  if site - WIN_LO <= a < site + WIN_HI]
    report = {'schema': 1, 'site': hex(site),
              'crash_insn': f'{crash[2]} {crash[3]} @ {hex(crash[0])}' if crash else None,
              'function': hex(func) if func is not None else None,
              'static_callers': sorted(hex(c) for c in callers),
              'rcx_chain': chain,
              'field': field,
              'null_checks': null_checks,
              'calls_made': calls_made,
              'window': [{'addr': hex(a), 'insn': f'{mn} {op}'} for a, _sz, mn, op in window]}
    args.out.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'rcx slice @ {hex(site)}: '
          f'{crash[2]} {crash[3]}' if crash else 'site not disassembled')
    print(f'  function: {hex(func) if func is not None else "?"} '
          f'callers={len(callers)}')
    for e in chain:
        print(f"  {e['reg']} <- {e.get('insn', '?')}"
              + (f" field={e['field']}" if 'field' in e else '')
              + (f" [{e['note']}]" if 'note' in e else ''))
    if field:
        print(f"  FIELD: [{field['base']} + {field['disp']}] "
              f"(loaded @ {field['loaded_at']})")
    for n in null_checks:
        print(f"  null-check?: {n['insn']} @ {n['site']} -> {n['next']}")
    print('no game bytes emitted')


if __name__ == '__main__':
    main()
