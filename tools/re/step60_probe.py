#!/usr/bin/env python3
"""Bisect one suspected fixed-30 Hz constant at a time (experimental).

Usage:
    python step60_probe.py --boot <pristine-60Hz-boot> --out <probe-boot>
        --set 0x564818=60.0 [--set 0x5647fc=15.0 ...]

    python step60_probe.py --boot <any-boot> --check 0x564818 [--check ...]
        (read-only: shows which value each address holds right now)

Copies --boot to --out with the given 4-byte float constants replaced.
REFUSES to touch anything unless every target currently holds exactly 30.0
(or 1/30 for step probes) and no relocation overlaps it: a wrong address, an
already-patched file or another game revision aborts with no output file.

Direction guide (see the hunt report for which sites use which operation):
  vmulss x * 30.0  (frame counts, e.g. total = duration * 30) -> probe 60.0
  vdivss x / 30.0  (frame -> second conversions)               -> probe 60.0
  vucomiss vs 30.0 (frame thresholds)                          -> probe 60.0
  vaddss x += 30.0 (per-tick accumulation)                     -> probe 15.0

Probe ONE constant per boot, test exactly one symptom, then delete the probe
boot. Generated boots derive from the user's game: keep them private, never
publish them. Supported identity: CUSA01593 01.02 JSTBOOT5 images only.
"""
import argparse
import hashlib
import pathlib
import struct
import sys

ORIGINALS = {struct.pack('<f', 30.0), struct.pack('<f', 1.0 / 30.0)}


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
    addr, _, value = spec.partition('=')
    if not addr or not value:
        raise ValueError(f'malformed --set {spec!r}, expected 0xADDR=float')
    return int(addr, 0), float(value)


def cmd_check(path, specs):
    """Print the current float at each address (read-only)."""
    data = bytes(path.read_bytes())
    image_off, _ = image_layout(data)
    for spec in specs:
        addr = int(spec, 0)
        (v,) = struct.unpack('<f', data[image_off + addr:image_off + addr + 4])
        print(f'{addr:#x} = {v!r}')
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--boot', type=pathlib.Path, required=True,
                   help='pristine boot copy (from prepare_timing_experiment.py + rate_constants.py)')
    p.add_argument('--out', type=pathlib.Path, required=True)
    p.add_argument('--set', action='append', default=[],
                   help='0xADDR=newfloat, repeatable; e.g. --set 0x564818=60.0')
    p.add_argument('--check', action='append', default=[],
                   help='print the current float at 0xADDR without writing anything; '
                        'e.g. --check 0x564818 (repeatable)')
    a = p.parse_args()
    if a.check:
        return cmd_check(a.boot, a.check)
    if not a.set:
        p.error('nothing to probe: pass at least one --set 0xADDR=float (or --check 0xADDR)')
    pairs = [parse_set(s) for s in a.set]
    data = bytearray(a.boot.read_bytes())
    image_off, relocs = image_layout(data)
    for addr, new in pairs:
        if any(t <= addr + 3 and addr < t + 8 for t in relocs if addr - 8 < t < addr + 4):
            raise ValueError(f'relocation overlaps constant {addr:#x}; refusing')
        cur = bytes(data[image_off + addr:image_off + addr + 4])
        if cur not in ORIGINALS:
            raise ValueError(f'constant {addr:#x} is not 30.0 or 1/30 '
                             f'(already probed, or another revision); refusing')
        data[image_off + addr:image_off + addr + 4] = struct.pack('<f', new)
    with a.out.open('xb') as f:
        f.write(data)
    print('PROBE ONLY:', ', '.join(f'{addr:#x}->{new}' for addr, new in pairs),
          '; output sha256:', hashlib.sha256(data).hexdigest())


if __name__ == '__main__':
    try:
        main()
    except ValueError as e:
        sys.exit(f'step60_probe: error: {e}')
