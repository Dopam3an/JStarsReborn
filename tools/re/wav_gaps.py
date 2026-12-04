#!/usr/bin/env python3
"""wav_gaps.py: find sample-to-sample discontinuities in a --dump-audio WAV (reviewer P4).

The dump records exactly what the game submitted (pre-device), so a jump here is a
producer-side glitch (game/conversion), while a clean WAV with audible crackling points
at the device/driver. Usage:
    python wav_gaps.py <prefix>.port2.wav [--threshold 0.3] [--top 20]
Threshold = fraction of full scale for |s[n+1]-s[n]| on either channel (default 0.3).
Only stdlib (wave module); S16 stereo/mono.
"""
import sys, wave

def main():
    path = sys.argv[1]
    thr = float(sys.argv[sys.argv.index("--threshold") + 1]) if "--threshold" in sys.argv else 0.3
    top = int(sys.argv[sys.argv.index("--top") + 1]) if "--top" in sys.argv else 20
    w = wave.open(path, "rb")
    n, ch, rate = w.getnframes(), w.getnchannels(), w.getframerate()
    assert w.getsampwidth() == 2, "expected S16"
    import struct
    raw = w.readframes(n)
    w.close()
    fmt = "<%dh" % (n * ch)
    s = struct.unpack(fmt, raw)
    jumps = []  # (frame, channel, delta_fullscale)
    step = 1 if ch == 1 else 2
    for c in range(ch):
        prev = s[c]
        for i in range(step if ch == 1 else 1, n):
            v = s[i * ch + c]
            d = abs(v - prev) / 32768.0
            if d >= thr:
                jumps.append((i, c, d))
            prev = v
    print(f"{path}: {n} frames, {rate} Hz, {ch} ch, threshold {thr} FS")
    print(f"discontinuities: {len(jumps)}")
    # per-10s histogram
    per10 = {}
    for (f, c, d) in jumps:
        per10.setdefault(int(f / rate / 10), []).append(d)
    for b in sorted(per10):
        ds = per10[b]
        print(f"  t={b*10}-{(b+1)*10}s: {len(ds)} jumps, max {max(ds):.3f} FS")
    for (f, c, d) in jumps[:top]:
        print(f"  frame {f} (t={f/rate:.3f}s) ch{c}: jump {d:.3f} FS")
    if not jumps:
        print("clean: no producer-side discontinuities at this threshold "
              "(if it still crackles, suspect device/driver)")

if __name__ == "__main__":
    main()
