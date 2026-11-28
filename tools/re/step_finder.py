#!/usr/bin/env python3
"""Static integer-stepper finder for the 60 FPS investigation (read-only).

The float-constant hunt (anim_step_hunt.py) is exhausted: remaining 2x-speed
suspects may be INTEGER mechanisms (counter++, tick % N, frame >= 30, table
index++) that no 30.0 search can find. This tool disassembles each suspect
function and reports the four live-debugger signatures statically:

  S1 int counter  : inc/dec on memory + cmp against 30 (0x1e) / 60 (0x3c)
  S2 accumulator  : addss/addps near one of the hunted 30.0 sites + comiss
  S3 table step   : integer index increment feeding an indexed load
                    (add/inc on reg/mem followed by use as [base+reg*scale])
  S4 time convert : mulss (x*30 or x/30) feeding cvttss2si (float->int index)

Plus per function: calls made, and static callers (who calls it), so the
call chain toward the animation-state write can be followed without a live
debugger. Guest code is translated at runtime, so guest breakpoints need a
guest->host mapping; this static pass works on the file alone.

Reads the owner's own eboot.bin and emits ADDRESSES ONLY. Refuses any other
build. Needs anim_hunt.json (same folder or --hunt) for function bounds.

Function bounds from call/jmp targets are heuristic: local branch targets
fragment real functions, so absence of a signature in a fragment proves
nothing. To compensate, every hunted 30.0 site additionally gets a fixed
instruction window scan (SITE_WIN_LO bytes before .. SITE_WIN_HI after),
reported under 'site_windows' regardless of fragment bounds.

Performance: two streaming passes over the executable segments, only the
suspect ranges are kept in memory (bisect-based bounds, no quadratic scan).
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
INT_LIMITS = {'0x1e': 30, '0x1f': 31, '0x3c': 60, '0x3d': 61, '0x2': 2,
              '30': 30, '31': 31, '60': 60, '2': 2}
MAX_INSNS = 4000  # cap for giant functions such as 0x365040
SITE_WIN_LO = 0x200  # bytes before each hunted 30.0 site
SITE_WIN_HI = 0x500  # bytes after each hunted 30.0 site


def analyze(body, hunt_sites):
    """Signature scan over a (addr, size, mnem, ops) list. Pure function."""
    s1, s2, s3, s4 = [], [], [], []
    made_calls = []
    for a, _sz, mn, op in body:
        if mn == 'cmp':
            m2 = re.search(r',\s*(0x[0-9a-f]+|\d+)\s*$', op)
            if m2 and m2.group(1) in INT_LIMITS:
                s1.append({'site': hex(a),
                           'note': f"cmp vs {INT_LIMITS[m2.group(1)]} [{op}]"})
        if mn in ('inc', 'dec') and 'ptr' in op:
            s1.append({'site': hex(a), 'note': f'{mn} {op}'})
        if mn in ('addss', 'addps', 'vaddss', 'vaddps') or \
           (mn == 'add' and 'ptr' in op and 'xmm' in op):
            s2.append({'site': hex(a), 'note': f'{mn} {op}'})
        if mn in ('comiss', 'vucomiss', 'vucomisd', 'ucomiss'):
            s2.append({'site': hex(a), 'note': f'{mn} {op}'})
        if mn in ('cvttss2si', 'cvtsi2ss', 'cvtss2si'):
            s4.append({'site': hex(a), 'note': f'{mn} {op}'})
        if mn == 'call' and re.fullmatch(r'0x[0-9a-f]+', op):
            made_calls.append({'site': hex(a), 'target': op})
    for i, (a, _sz, mn, op) in enumerate(body):
        if re.search(r'\[\s*\w+\s*\+\s*\w+\s*\*\s*[248]\s*\]', op):
            stepper = [hex(w[0]) for w in body[max(0, i - 6):i]
                       if w[2] in ('inc', 'dec', 'add')]
            if stepper:
                s3.append({'site': hex(a),
                           'note': f'indexed load after {",".join(stepper)}'})
    for site_addr in hunt_sites:
        for a, _sz, mn, _op in body:
            if mn in ('cvttss2si', 'cvtss2si') and 0 < a - site_addr < 0x60:
                s4.append({'site': hex(a),
                           'note': f'int-convert {hex(a - site_addr)}B after '
                                   f'30.0 site {hex(site_addr)}'})
    return {'S1_int_counter': s1, 'S2_accumulator': s2,
            'S3_table_step': s3, 'S4_time_convert': s4,
            'calls_made': made_calls}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=pathlib.Path,
                        help='folder containing the owned eboot.bin (CUSA01593 01.02)')
    parser.add_argument('--hunt', type=pathlib.Path, default=None,
                        help='anim_hunt.json (default: same folder as game)')
    parser.add_argument('--functions', type=str, default=None,
                        help='comma-separated hex function starts to scan instead of '
                             'the hunt list (e.g. 0x8f213,0x303e0); bounds still '
                             'come from the call-target map')
    parser.add_argument('--containing', type=str, default=None,
                        help='hex address: scan the function that contains it '
                             '(resolves the enclosing call-target start first)')
    parser.add_argument('--mnemonics', action='store_true',
                        help='include the bare mnemonic sequence of each scanned '
                             'function (no operands/bytes; same category as the '
                             'operation names in anim_hunt.json)')
    parser.add_argument('--skip', action='append', default=[],
                        help='guest range to treat as DATA (jump-table offsets, '
                             'not code), e.g. 0x18cf2c,0x30; repeatable. Any '
                             'decoded hit inside is dropped (S1/S2/S3/S4, '
                             'windows and phantom calls alike). Use tables.py '
                             'to find these ranges first.')
    parser.add_argument('--out', type=pathlib.Path, required=True)
    args = parser.parse_args()
    hunt_path = args.hunt or (args.game / 'anim_hunt.json')
    m = module(args.game / 'eboot.bin')
    if m['sha256'] != SUPPORTED_SHA256:
        parser.error('unsupported eboot identity; do not scan another revision')
    hunt = json.loads(hunt_path.read_text(encoding='utf-8'))
    if args.functions:
        funcs = sorted(int(x.strip(), 16) for x in args.functions.split(',')
                       if x.strip())
    else:
        funcs = sorted(int(s['function'], 16) for s in hunt['suspect_functions'])
    hunt_sites = {}
    for s in hunt['suspect_functions']:
        for r in s['references']:
            hunt_sites[int(r['site'], 16)] = r['operation']

    elf = m['elf']
    segs = [(seg['vaddr'], elf[seg['offset']:seg['offset'] + seg['filesz']])
            for seg in m['ph'] if seg['type'] == 1 and seg['flags'] & 1]

    def new_cs():
        md = Cs(CS_ARCH_X86, CS_MODE_64)
        md.skipdata = True
        md.detail = False
        return md

    # Pass 1 (streaming): collect call targets for function bounds.
    call_targets = set()
    for vaddr, data in segs:
        for a, _sz, mn, op in new_cs().disasm_lite(data, vaddr):
            if mn == '.byte':
                continue
            if mn in ('call', 'jmp') and re.fullmatch(r'0x[0-9a-f]+', op):
                call_targets.add(int(op, 16))
    starts = sorted(call_targets)

    if args.containing:
        c = int(args.containing, 16)
        i = bisect.bisect_right(starts, c) - 1
        if i < 0:
            parser.error('address below first known function start')
        funcs = [starts[i]]
        print(f'containing function for {args.containing}: {hex(starts[i])}')

    bounds = {}
    for f in funcs:
        i = bisect.bisect_right(starts, f)
        end = starts[i] if i < len(starts) else f + 0x10000
        bounds[f] = (f, end)
    win_bounds = {s: (s - SITE_WIN_LO, s + SITE_WIN_HI) for s in hunt_sites}

    # Pass 2 (streaming): keep only instructions inside suspect ranges or
    # site windows, plus the (much smaller) global call list.
    # Guest ranges marked --skip (jump tables) are dropped outright: linear
    # decode turns their offset bytes into phantom inc/dec/cmp/call hits.
    skips = []
    for spec in args.skip:
        a, _, ln = spec.partition(',')
        skips.append((int(a.strip(), 16),
                      int(a.strip(), 16) + int(ln.strip(), 16)))

    def skipped(a):
        return any(lo <= a < hi for lo, hi in skips)

    bodies = collections.defaultdict(list)
    windows = collections.defaultdict(list)
    calls = []
    dropped = 0
    for vaddr, data in segs:
        for a, sz, mn, op in new_cs().disasm_lite(data, vaddr):
            if mn == '.byte':
                continue
            if skipped(a):
                dropped += 1
                continue
            if mn == 'call' and re.fullmatch(r'0x[0-9a-f]+', op):
                calls.append((a, int(op, 16)))
            for f, (fs, fe) in bounds.items():
                if fs <= a < fe:
                    bodies[f].append((a, sz, mn, op))
                    break
            for s, (ws, we) in win_bounds.items():
                if ws <= a < we:
                    windows[s].append((a, sz, mn, op))

    callers = collections.defaultdict(set)
    for caller_addr, t in calls:
        i = bisect.bisect_right(starts, caller_addr) - 1
        cf = starts[i] if i >= 0 else caller_addr
        callers[t].add(cf)

    report = []
    for f in funcs:
        fstart, fend = bounds[f]
        full = bodies.get(f, [])
        body = full[:MAX_INSNS]
        if not body:
            continue
        sigs = analyze(body, [s for s in hunt_sites if fstart <= s < fend])
        if args.mnemonics:
            sigs['pattern'] = [mn for _a, _sz, mn, _op in body]
        sigs.update({
            'function': hex(f),
            'range': [hex(fstart), hex(fend)],
            'insns': len(body),
            'truncated': len(full) > MAX_INSNS,
            'static_callers': sorted(hex(c) for c in callers.get(f, set())),
        })
        report.append(sigs)
    site_windows = []
    for s in sorted(hunt_sites):
        w = sorted(windows.get(s, []), key=lambda t: t[0])[:MAX_INSNS]
        if not w:
            continue
        sigs = analyze(w, [s])
        sigs.update({'site': hex(s), 'operation': hunt_sites[s],
                     'insns': len(w)})
        site_windows.append(sigs)
    args.out.write_text(json.dumps({'schema': 2, 'functions': report,
                                    'site_windows': site_windows,
                                    'skipped_ranges': args.skip,
                                    'skipped_insns': dropped},
                                   indent=2) + '\n', encoding='utf-8')
    print(f'Stepper scan: {len(report)} functions, '
          f'{len(site_windows)} site windows, {dropped} table bytes skipped; '
          f'no game bytes emitted')
    for r in report:
        hit = ', '.join(f'{k}={len(r[k])}' for k in
                        ('S1_int_counter', 'S2_accumulator',
                         'S3_table_step', 'S4_time_convert') if r[k])
        print(f"  {r['function']}: {r['insns']} insns"
              + (f' TRUNCATED@{MAX_INSNS}' if r['truncated'] else '')
              + (f' [{hit}]' if hit else ' [no signatures]')
              + f" callers={len(r['static_callers'])}")
    for w in site_windows:
        hit = ', '.join(f'{k}={len(w[k])}' for k in
                        ('S1_int_counter', 'S2_accumulator',
                         'S3_table_step', 'S4_time_convert') if w[k])
        if hit:
            print(f"  window {w['site']} ({w['operation']}): [{hit}]")


if __name__ == '__main__':
    main()
