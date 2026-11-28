# Native 60 FPS candidate

Tested on Windows on 2026-11-02. The engine-rate candidate fixes the measured
battle-countdown speed at approximately 60 real rendered FPS and completed one
scripted Free Battle through its results/rematch screen. This is an opt-in
experiment, **not a complete validation of movement, combat, physics or effects**.
The normal launcher and its 30 FPS default are unchanged.

## What changed

The presentation-only override left the engine's configured rate at 30. A first
guest-side experiment changed presentation mode from 2 to 1, also changing its
returned counter step from 2 to 1. That still produced a double-speed battle
timer. The presentation counter is not a sufficient simulation-clock fix.

A hardware write watchpoint on the live countdown identified its writer at
image-relative `0xb0dd2`. The countdown is computed from a frame limit and elapsed
integer frames; `0xb1004` and `0xb100b` advance the elapsed counters. Its conversion
to seconds calls `0x404360`.

Following that getter established the game's configured update rate:

| RVA | Role |
| --- | --- |
| `0x1e01b1` | Initializes the engine rate to 30 before the main loop. |
| `0x404330` | Stores integer and float representations of the configured rate. |
| `0x404350` | Float rate getter; 83 static direct-call references found. |
| `0x404360` | Integer rate getter; 61 static direct-call references found. |
| `0x7a88c0` / `0x7a88c4` | Float / integer rate storage. |
| `0x433e6a` | Passes the presentation mode into the game's virtual presentation function. |

Several inspected float-getter callers divide step values by this rate, and
others multiply durations by it. This supports testing the engine setting before
individually changing constants. Reference counts are static observations, not
proof that every subsystem uses the setting.

The second candidate changes the initializer to 60 and requests presentation
mode 1 from startup. Starting afresh matters: a 300-second battle initializes
18,000 elapsed-frame units instead of 9,000. Changing the setting in the middle
of a match would reinterpret existing frame counts.

No host clock, audio clock, network clock, shader or renderer implementation is
modified. This is fixed-rate 60 FPS work; arbitrary unlocked rates are not yet
implemented or tested.

## Measured result

Private run identifier: `native-rate60-20261103-031438` (UTC start). The run used
the existing scripted Free Battle input, muted audio output and a fresh test-save
directory. It ran to the configured 420-second stop, exit 7, without a fault.
Captures showed combat, character changes and the results/rematch screen.

An uninterrupted interval from the read-only observer:

| Measurement | Start | End | Difference |
| --- | ---: | ---: | ---: |
| Observer wall time, seconds | 10 | 55 | 45 |
| Guest frame counter | 11,191 | 13,880 | 2,689 |
| Elapsed battle frames | 132 | 2,821 | 2,689 |
| Displayed remaining seconds | 297 | 252 | 45 |

At the verified internal rate of 60, 2,689 battle frames represent 44.8167 seconds
in 45 real seconds: **0.99593x speed**, with **59.756 real frames/s**. Subsequent
samples included a stopped battle clock and are not included in this uninterrupted
rate calculation. This does not establish that attacks, movement or effects all
run at their original speed.

## Reproduce without changing the installed game

Supported identities:

- CUSA01593 01.02 eboot SHA256:
  `d43b7b5db10b5808c06691b27ef0ce1b5d27da6b1e07d811db5bea125ceaed54`
- Original prepared boot SHA256:
  `8d356ebed54bdc6f985a9c88bbf48af370b6941aa9fe6225bf374d96411ef652`
- Tested runtime SHA256:
  `e185b77c93b0ed5ed76d56c5cc3f306087b0eb7d5f146f76484a3c5811c1a181`
- Generated 60 FPS candidate boot SHA256:
  `192ce218c49ec6c28aab9a0b6881eb6b95ac24968da3c9d8d5fdc3cd9a4104cb`

From the source root, substitute local paths:

```powershell
./tools/run_native60_experiment.ps1 -Runtime <runtime-exe> -Boot <prepared-boot> -Game <owned-game-folder> -WorkDir <private-test-folder> -Python <python-exe>
```

The launcher defaults to volume 0, creates a separate boot copy and test-save
directory, and verifies all supported input hashes. `-PrepareOnly` checks and
generates the candidate without starting the game. `-Volume 50` enables sound
when wanted; `-MaxSeconds 420` gives a bounded diagnostic run. Without a time
limit, close the game window to finish the test.

`tools/re/prepare_timing_experiment.py` also validates original instructions,
executable-page padding and relocation overlap. It refuses an existing output.
Six synthetic patch tests pass. The launcher preparation path reproduces the
same candidate hash as the tested run.

`tools/re/observe_battle_timing.py` can observe a selected test PID on Windows:

```text
python tools/re/observe_battle_timing.py --pid <test-pid> --seconds 60 --interval 5 --out <new-scalar-report.jsonl>
```

It validates the rate getter and countdown vtable and reports counters only.
Raw runtime logs and generated boot files remain private. Do not commit or
redistribute the generated boot image, which contains game data.

## Remaining validation

The follow-up static rate-consumer audit found integer clocks that advance by
`300 / engine_rate` units per update, using truncated integer division. At 60 Hz
this is exactly five units per update. At 120 Hz it is two, giving 240 units per
second instead of 300: these clocks would run 20% slow at sustained 120 updates/s.
Rates dividing 300 avoid this particular truncation; that alone does not make
them supported. The experiment deliberately accepts only 30 and 60.

The highest-priority unclassified fixed-step lead is `0x2f8d70`: the multiply at
`0x2fa15c` uses `1/30`, accumulating into object field `+0x160` and clamping to
`+0x34`. Its playback-like structure does not establish that it controls character
animation. Capture a live object and callers before patching it. Fade/blend leads
at `0x255120` / `0x255180` and `0x1ee120` / `0x1ee180` also use fixed 30 Hz
scaling. Authored animation sample rates and unrelated constants must be preserved.

See [the pinned Bloodborne source comparison](BLOODBORNE_REFERENCE.md) for
subsystem timing and temporal-rendering methods, and their limits.

### Follow-up live trace, 2026-11-03

A second muted native60 run reached Free Battle. A one-hit hardware execution
breakpoint at `0x2fa15c` captured input scale `xmm0 = 1.0`, object vtable RVA
`0x7b0f30`, clock zero, duration 0.25, and active flag 1. The captured stack
included return sites `0x43c67` and `0x79b0c`, consistent with the static caller.
Thus the fixed-step path executes in battle and this invocation was not supplied
half-speed input. This does not establish the object's update frequency or prove
that it governs character animation. No new gameplay patch was applied.

The caller obtains its scale through `0x3c2d0` / `0x8a640`; the latter returns
object field `+0x10` when its pause-like field `+0xc` is zero, otherwise zero.
A later 35-second read-only sample of the captured object found its clock
unchanged while guest frames continued. That inactive interval cannot measure
playback speed. Next: sample immediately on an active transition, establish the
owning subsystem, and compare its duration at 30 and 60 FPS.

The battle observer completed its 45-second report with the repaired deadline
handling. Its uninterrupted 10-to-45-second interval advanced 2,098 battle and
guest frames over 35 real seconds: 34.9667 game seconds at rate60, approximately
0.99905x. Earlier samples included stopped battle time and are excluded. Debugger
attachment can perturb timing, so this remains diagnostic evidence, not a
performance benchmark or full gameplay-parity result.

Compare movement distance, jump duration, attack/recovery timing, hit windows,
projectiles, AI, camera and effects against 30 FPS. Repeat with multiple
characters/stages, pause/resume, low-framerate stalls, cutscenes and match
transitions. Validate input responsiveness and sound separately. The completed
scripted match establishes basic stability and timer behavior, not full parity.
FSR frame generation, arbitrary unlocked rates and online determinism are
separate unfinished work.

## Auto fps (reduced steering), 2026-11-27 (experimental, unvalidated in hardware)

`--frame-rate auto` (launcher: "Auto fps" checkbox next to "60 fps") boots the
same 60 calibration and then steers it live toward the measured speed. A sampler
thread reads the flip-driven master tick `[0x8226bc]` and the engine-tick
callback counter `[0x81a1f8]` 4x a second, smooths both (EMA 0.4, fast
attack 0.7 on jumps > 8/s, snap on jumps > 15/s confirmed in 2 consecutive
samples), and steers ONLY:

- the visual-gate increment (`VINCR = 65536*30/engine-ticks/s`, fractional
  accumulator, same cave), so the gated updater still fires 30/s at any tick
  rate >= 30;
- the six known time-base literals as FRACTIONS of the measured rate
  (`1/60` battle/playback clock -> `1/ec`, five `30.0` fades -> `ec`): no
  59/60 flap and no staircase on transitions, just a smooth ramp. The integer
  R in the log is display only.

The engine-rate storage (float/int `0x7A88C0/4`) is NEVER rewritten live:
unknown consumers may cache it or divide by it, and the static hunt says we
have no inventory of them (second opinion P2). Below ~30 ticks/s the gate
cannot compensate (increment saturates at 65536 = every tick), so the gate
saturates (updater = tick rate) and the literals follow the real rate down:
heavy scenes slow down uniformly instead of mixing speeds (clamped at 20);
pause/loading stalls hold the calibration — including engine-only stalls
(ticks < 20/s while flips keep going = loading, not a rate), with a ~20 s
bound so a genuinely sustained sub-20 rate is still followed. On stall entry
the calibration rolls back 4 samples (the falling samples already drag the
EMA/literals before the threshold trips); the first post-stall sample is
discarded (it straddles the transition) and a jump > 15/s applies on the 2nd
consecutive jumped sample. Fade literals rewrite behind a 1.5 % deadband
(durations are captured at fade start, so jitter must not rewrite them
mid-fade); snap always writes. VINCR is rewritten only when it changes.
Only aligned data words are written after boot; no code is patched live,
and every change is logged (`dyn-rate:` lines: flips/s, engine-ticks/s,
increment, literals). Steering starts only after the game publishes 60/60.0f
itself. `JSTARS_NO_VGATE=1` disables the gate and the sampler (static 60
without gate). The pad phase-align (default on) predicts each tick's gate
outcome from live VACC+VINCR, so menu edges land on live ticks for steered
increments too, not just static 32768.

game-23 settled the open tick-coupling question: flips hold ~59/s (display
vsync) while engine-ticks vary 28-60 with scene workload — ticks are
workload-driven, not flip-locked. game-24 found the first-intro-fast bug:
battle load stalls engine-ticks (~6/s) while flips keep going, the EMA
followed down to the floor, and the first character intro ran fast
(saturated gate + fast literals) until it recovered ~1-2 s later; the
stall-hold + scene-snap above fix exactly that (second opinion v8 shaped the
final form: rollback ring, 2-sample confirm, 1.5 % deadband, 20 s bound).
game-25 closed the loop on hardware (336 s, exit 0, rev `2026-11-28h`): stall-hold +
4-sample rollback fires on both loads (`60 flips/s 0 ticks/s, rolled back 4 samples`), no
post-load staircase; per-load sequence stall -> hold -> snap to ~20 (ramping engine,
~0.5 s) -> snap to 60; 10 scene-change snaps clean; sustained battle ticks 34-46 with
smooth steering; 10 align fallbacks autorecovered, 0 watchdogs. Second opinion v9
approves closure with no further iteration (intermediate snap-to-20 accepted as a real
engine ramp, ~20 s bound kept, 1.5 % deadband + snap-always-writes kept). Safety
semantics confirmed in `dyn_rate_thread`: (1) the discarded first post-stall sample and
the snap-to-~20 are two different samples — stall exit with a jump arms `pend=1` and
discards that sample, the snap applies on the 2nd consecutive jumped sample, which still
shows the ramping engine; (2) at the ~20 s / 80-sample bound the hold simply expires and
normal tracking resumes from the frozen pre-stall calibration, so a genuinely sustained
sub-20 rate snaps within ~0.5 s — stale calibration is used for at most 2 samples, never
indefinitely. Known limitation by design (P2): consumers tied to the rate storage
`0x7A88C0/4` (still 60) are NOT compensated, so below 60 ticks/s they run in
slow motion while the gated updater + 6 literals track real time — mixed
speeds outside the gate. There is no consumer inventory to steer them.
Open control (reviewer Q4, needs no new build): does the first intro also run
fast in static `--frame-rate 60`? With constant literals there is no EMA to
blame — if static shows it too, the "state initialized during the stall"
hypothesis wins. Prediction: updater ~1x at any tick rate
>= 30; integer clocks (`300/rate` truncation) and already-initialized
durations still wobble on fast transitions, and sub-30 scenes slow down
uniformly (coherent slow-motion, no mixed speeds). The `dyn-rate:` log also settles the open tick-coupling
question: if engine-ticks/s stays 60 while flips/s drops, ticks are wall-clock
driven (no slowdown, only choppiness); if both drop together, ticks are
flip-locked.

## Visual parity gate, 2026-11-27 (validated: menus/attacks back to 1x at 60)

Menus, menu fire, confirmation/loading screens, character intros (lip-sync) and
attacks/defenses ran ~2x fast at 60 flips/s while locomotion, battle clock,
audio and video stayed correct. A long static+dynamic hunt closed every other
lead: 11 float probes dead (no `1/30` or `30.0` left in f32 or f64), the
integer-counter hunt exhausted (allocator depth counter, spawn chain, event
queues, transition counter `0x43b880`), and the tick circuit mapped (master
`0x8226bc` flip-driven 60/s in both modes, publisher `0x433c6e`, engine-tick
callback `0x3243f0`, mirrors `0x81f370/74/78/820fb0` all absolved).

The visual updater behind tick-loop vcall `[rax+0x18]` at `0x1e0260`
(fn `0x1e0030`) advances one fixed step per call with no rate input: freezing
it with NOPs leaves a black screen with engine/GPU/clock alive at 60 flips/s.
The same manager object drives menus and battle attacks, while locomotion uses
another path, so gating this vcall is safe for movement.

`native_rate_patch` (rate 60 only) now installs a second trampoline next to the
presentation-mode one: `SITE2 0x1e025d` (`mov rax,[rdi]; call [rax+0x18]`,
6 bytes) jumps to `VCAVE 0x7301a0`, a fractional accumulator (acc += `VINCR`
per tick (`VINCR` store, `0x7301f4`), fire when acc >= 65536). Static 60 uses `VINCR` 32768
= every other tick (the parity behaviour); `--frame-rate auto` steers it live.
Storage at `0x7301ec` (flag/acc/incr; VLOG packs acc/incr/hits/rdi from the
same base), clear of the widescreen cave and the trace cave at `0x730200`.
The cave pushes `rdx` (saved scratch for the accumulator) AND `rax` (padding)
so the gated call keeps 16-byte stack alignment; both paths pop both.
The gate state lives in the RX code segment, so after segment protection the
loader re-opens four pages RWX (same as the runtime thunks): the cave page
`0x730000` plus the literal pages `0x585000`/`0x579000`/`0x575000` (auto mode
rewrites the six literals live). Without this the first gated tick faults
writing its accumulator (game-17: write access to `VACC` at `eboot+0x7301b7`
on tick 1, `edx` = acc after the first add).
Revision history: the first fractional build pushed only `rdx`, leaving the
gated call 8 bytes off — boot crashed deterministically ~700ms in
(`0xc0000005` at `eboot+0x33868d`, `vmovaps` in resource-chunk parser
`0x338670` reached via the tick chain with `rsp%16==8`). It looked like a
first-tick-fire problem (`acc` 0x8000 vs 0 crashed byte-identically) but
game-14’s push-free gate had fired tick 1 fine; the real killer was alignment.
The next build then overlapped its own storage (69-byte code over `0x7301e2`)
and would have faulted on the RX store next. Same guard pattern as the first
trampoline: original-byte check, empty-cave check, relocation-overlap check.
If menus/attacks now run at normal speed with locomotion unchanged, the model
is confirmed; report the `EXPERIMENTAL` log line (it names the parity gate)
plus the observation.

`JSTARS_VLOG=1` (diagnostic, needs the gate on) adds 13 bytes to the cave
that log every tick's `rdi` + a hit counter, plus a sampler thread reporting
distinct objects and rates (`vlog:` lines) — it answers whether `SITE2`
serves objects other than the menu manager (second opinion P1).
