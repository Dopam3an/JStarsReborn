#!/usr/bin/env python3
"""Bisect one code site at a time with same-size byte patches (experimental).

Usage:
    python code_probe.py --boot <pristine-60Hz-boot> --out <probe-boot>
        --set-byte 0x18cf2f:ff4fec=909090 [--set-byte ...]

    python code_probe.py --boot <any-boot> --check 0x18cf2f:3 [...]
        (read-only: shows current bytes without writing anything)

Copies --boot to --out with the given byte runs replaced SAME-SIZE.
REFUSES to touch anything unless every target currently holds exactly
the ORIG bytes and no relocation overlaps it: a wrong address, an
already-patched file or another game revision aborts with no output file.

Same safety model as step60_probe.py (floats), extended to code:
relocation-overlap guard + original-bytes verification + no-clobber
output ('xb'). Only same-length replacements: no shifting, no caves.

Policy: one INSTRUCTION (all its dynamic paths) per boot, test exactly
one symptom, then delete the probe boot. Generated boots derive from the
user's game: keep them private, never publish them. Supported identity:
CUSA01593 01.02 JSTBOOT5 images only.
"""
import argparse
import hashlib
import pathlib
import struct
import sys


def image_layout(data):
    """(image offset in the file, set of relocation targets) for a JSTBOOT5 prepared image."""
    if data[:8] != b'JSTBOOT5' or len(data) < 104:
        raise ValueError('expected JSTBOOT5')
    h = struct.unpack_from('<12Q', data, 8)
    size, _entry, ns, nr, ni = h[:5]
    nm = h[11]
    if not (1 <= ns <= 64 and 1 <= nm <= 8 and nr <= 1000000 and ni <= 100000):
        raise ValueError('invalid metadata limits')
    off = 104 + nm * 56
    nb = struct.unpack_from('<Q', data, off)[0]
    if nb > ni:
        raise ValueError('invalid binding count')
    off += 8 + nb * 24
    reloc_off = off + ns * 24 + ni * 128
    image_off = reloc_off + nr * 32
    if image_off + size != len(data):
        raise ValueError('unexpected image layout')
    targets = {struct.unpack_from('<Q', data, reloc_off + i * 32)[0] for i in range(nr)}
    return image_off, targets


def parse_set(spec):
    addr, _, rest = spec.partition(':')
    orig, _, new = rest.partition('=')
    if not addr or not orig or not new:
        raise ValueError(f'malformed --set-byte {spec!r}, expected 0xADDR:ORIGHEX=NEWHEX')
    ob, nb = bytes.fromhex(orig), bytes.fromhex(new)
    if len(ob) != len(nb) or not ob:
        raise ValueError(f'same-size replacements only in {spec!r}')
    return int(addr, 0), ob, nb


def cmd_check(path, specs):
    """Print the current bytes at each address (read-only)."""
    data = bytes(path.read_bytes())
    image_off, _ = image_layout(data)
    for spec in specs:
        addr, _, length = spec.partition(':')
        addr, length = int(addr, 0), int(length, 0)
        cur = bytes(data[image_off + addr:image_off + addr + length])
        print(f'{addr:#x} = {cur.hex()}')
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--boot', type=pathlib.Path, required=True,
                   help='pristine boot copy (from prepare_timing_experiment.py + rate_constants.py)')
    p.add_argument('--out', type=pathlib.Path, required=True)
    p.add_argument('--set-byte', action='append', default=[],
                   help='0xADDR:ORIGHEX=NEWHEX, same lengths, repeatable')
    p.add_argument('--check', action='append', default=[],
                   help='print current bytes at 0xADDR:LEN without writing; '
                        'e.g. --check 0x18cf2f:3 (repeatable)')
    a = p.parse_args()
    if a.check:
        return cmd_check(a.boot, a.check)
    if not a.set_byte:
        p.error('nothing to probe: pass --set-byte 0xADDR:ORIG=NEW (or --check 0xADDR:LEN)')
    triples = [parse_set(s) for s in a.set_byte]
    data = bytearray(a.boot.read_bytes())
    image_off, relocs = image_layout(data)
    for addr, ob, nb in triples:
        n = len(ob)
        if any(t <= addr + n - 1 and addr < t + 8 for t in relocs if addr - 8 < t < addr + n):
            raise ValueError(f'relocation overlaps bytes {addr:#x}; refusing')
        cur = bytes(data[image_off + addr:image_off + addr + n])
        if cur != ob:
            raise ValueError(f'bytes at {addr:#x} are {cur.hex()}, not {ob.hex()} '
                             f'(already probed, desynced decode, or another revision); refusing')
        data[image_off + addr:image_off + addr + n] = nb
    with a.out.open('xb') as f:
        f.write(data)
    print('PROBE ONLY:', ', '.join(f'{addr:#x}:{ob.hex()}->{nb.hex()}'
                                   for addr, ob, nb in triples),
          '; output sha256:', hashlib.sha256(data).hexdigest())


if __name__ == '__main__':
    try:
        main()
    except ValueError as e:
        sys.exit(f'code_probe: error: {e}')
