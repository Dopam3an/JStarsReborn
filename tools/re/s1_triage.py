#!/usr/bin/env python3
"""S1 triage for the 60 FPS investigation (pure JSON post-processor).

The S1 hit list (inc/dec + cmp vs N) mixes loop counters, per-tick
countdown timers, and plain mode/flag checks (cmp vs 2). This tool
correlates, per range, every S1 site with same-field writers found in
the same range's S1/S3 notes:

  * a real counter/timer shows writers (inc/dec/add/sub/mov) on the
    SAME [base+off] field nearby;
  * a twice-checked state field shows no writer in range (state lives
    elsewhere) or writers far away;
  * cmp vs 2 with no writers is almost certainly a mode/flag check.

Reads step_scan.json (schema 2+, step_finder.py v3). Emits ADDRESSES
ONLY. Touches no game binary.
"""
import argparse
import json
import pathlib
import re


def mem_of(note):
    """Innermost [base+off] from a note's operand text, size-prefix free."""
    insides = re.findall(r'\[([^\[\]]+)\]', note)
    if not insides:
        return None
    return re.sub(r'\s+', ' ', insides[-1]).strip()


WRITER = re.compile(r'(inc|dec|add|sub|mov|xor|and|or)\b')


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('scan', type=pathlib.Path,
                        help='step_scan.json from step_finder.py v3 (schema 2)')
    parser.add_argument('--out', type=pathlib.Path, required=True)
    args = parser.parse_args()
    d = json.loads(args.scan.read_text(encoding='utf-8'))
    assert d.get('schema', 1) >= 2, 'need schema 2 (v3) input'

    out = []
    for entry in d['functions'] + d.get('site_windows', []):
        notes = []
        for key in ('S1_int_counter', 'S3_table_step'):
            for s in entry.get(key, []):
                notes.append((int(s['site'], 16), s['note']))
        triaged = []
        for s in entry.get('S1_int_counter', []):
            addr = int(s['site'], 16)
            mem = mem_of(s['note'])
            writers = sorted({hex(a) for a, n in notes
                              if a != addr and mem and mem_of(n) == mem
                              and WRITER.match(n)})
            m = re.search(r'cmp vs (\d+)', s['note'])
            triaged.append({'site': s['site'], 'field': mem,
                            'limit': int(m.group(1)) if m else None,
                            'same_field_writers': writers})
        label = entry.get('function', 'window ' + entry.get('site', '?'))
        out.append({'range': label, 's1_triage': triaged,
                    's3_count': len(entry.get('S3_table_step', []))})
    args.out.write_text(json.dumps({'schema': 1, 'triage': out},
                                   indent=2) + '\n', encoding='utf-8')
    print(f'S1 triage: {len(out)} ranges; no game bytes emitted')
    for r in out:
        if not r['s1_triage']:
            continue
        print(f"  {r['range']}:")
        for t in r['s1_triage']:
            w = ','.join(t['same_field_writers']) if t['same_field_writers'] else 'NONE-IN-RANGE'
            print(f"    {t['site']} field=[{t['field']}] limit={t['limit']} writers: {w}")


if __name__ == '__main__':
    main()
