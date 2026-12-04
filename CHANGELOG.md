# Change log

## Unreleased (v15.3: deferred activation automatic by default)

- **A/B fps 291: +19% in the CPU-bound 3D story map, 0 crashes** (`game-ab-fps-parked.log`
  vs `game-ab-fps-deferred.log`, same scripted route `pad-fps-battle.txt`, `--frame-rate 60`,
  `--max-seconds 360`, both exit 7): menus identical at 60.0 (t=5-140s control phase);
  world-map phase (t=155-360s) parked ~= 40.0 fps flat vs deferred ~= 47-49 fps
  sustained. Faults 27.3M -> 15.9M (-42%; 75.9k/s -> 44.1k/s). Deferred trigger fired
  at first compute dispatch on map load (t~=143s), so the whole measured map phase ran
  armed (39 sites, 2618 bytes). No FAULT in either run.
- **Deferred is now automatic**: `jsi_fast_defer_armed()` returns true unless
  `JSTARS_FAST_DEFER=0|off|no`; trigger defaults `JSTARS_FAST_DEFER_MS=150000` /
  `JSTARS_FAST_AFTER_COMPUTE=1` (shown with `[default]` in the `fast-defer: armed`
  line; explicit values still override). `JSTARS_LZCNT_FASTPATH=1` +
  `JSTARS_FAST_DEFER=0` restores the old immediate boot-time fast path for
  experiments; `JSTARS_FAST_DEFER=0` alone = parked rev-28h behavior.
  `JSTARS_NO_LZCNT_FASTPATH` / `JSTARS_NO_LZCNT_PATCH` keep working as full off
  switches. Still Windows-only; Linux behavior unchanged.

## Unreleased (v15.2: deferred = record at boot, patch the recorded list at trigger)

- **Deferred v15.2 (raw boot hangs 3/3, so boot goes back to UD2)**:
  `game-ab-deferred-2.log` (39 s), a second run (61 s) and `game-ab-deferred-3.log`
  (61 s) all stall the same way: after `SubmitGfx #0/#1` the game never presents
  again (GPU stats `draws=0 flips=1`, then 0 frames until manual close), no FAULT,
  no crash, trigger never reached (150 s timer). Diverges from healthy parked
  right after `SetPsShader` (no `IsUserPaEnabled`/update/`Submit #2`). Boot is
  parked except for raw-vs-UD2 bytes plus the live defer thread (nullfix
  verified OFF; generic emulation alive, 1025 emulated then silence).
  Parked on the NEW exe boots instantly and plays into battle (`game-ab-parked-
  plain-battle-2.log`), so the cold-shader-cache hypothesis is dead and raw boot
  (or generic-vs-side-table emulation) is guilty until proven otherwise.
  v15.2: `jsi_patch_code()` ALWAYS rewrites (no defer skip — boot is
  bit-identical to parked); `jsi_fast_patch_lzcnt()` in defer mode RECORDs the
  normal fast selection while bytes are raw (`{start, olen, orig[15]}`, same
  scan gates incl. simulated `last_end`) without patching anything; the trigger
  rebuilds each recorded site into `JIT+0x8000` and live-patches it via the new
  `jsi_commit_site()` (per-site RWX/UD2-or-jmp/tail-first, boot scan untouched).
  Any site that fails to rebuild identically is refused, never half-patched.
  If v15.2 boots, the thread is exonerated and raw boot was the hang; if it hangs
  too, the thread (or the env) is it — next would be spawning the thread lazily.
- **Parked control on the new exe: INSTANT** (`game-ab-parked-plain-battle-2.log`,
  839 lines + `run-ab-parked-plain-battle-2.log`): intro video + `AvPlayerClose`
  (1314 frames), real battle with dispatches, 60.00 fps frame timing, live pad
  input, manual close, 0 FAULTs. H2 (cold cache) dead, H1 (deferred boot) confirmed.

## Unreleased (v15.1: nullfix verdict + deferred fix — two self-inflicted bugs)

- **Nullfix verdict: NEGATIVE as a fix (mask works once, then dies)**:
  `game-ab-c1-nullfix.log`: `nullfix: #1` fired correctly at `0x222f5`
  (`rcx==0`, fault addr `0x4 -> zero page`, classic husk object
  `rdi=0x8bf0e3de8`, video thread, +48 ms after `AvPlayerClose`), then 25 ms
  later a second fault — execute attempt at `rip=0x2` (DEP access 8) — killed
  the run. The masked instruction survives, but the downstream use of the null
  husk does not (the virtual dispatch walks zeros into a wild fetch). Masking
  confirmed insufficient: the null object is not benign, its real contents are
  needed. Nullfix stays as a diagnostic only; no code change.
- **Deferred fix (TWO self-inflicted bugs, both in v15.0, both fixed)**:
  `game-ab-deferred.log` showed `fast-defer: done (0 site(s) armed, 0 bytes)`
  then a new crash 11 ms later at `eboot+0x4a0ec7` (CRI thread write to guest
  data `0x8254a4`). Causes: (1) boot still rewrote every LZCNT/TZCNT to UD2,
  so the deferred re-scan found 0 raw sites — `jsi_patch_code()` now skips the
  UD2 rewrite in defer mode (raw `#UD`s emulate generically via
  `jsi_handle_fault`'s live-decode path, same `jsi_emulate` both ways, so boot
  behaves parked); (2) the trigger RWX'd the WHOLE image and restored it to
  RX, stripping W from data segments — the protection is now per-site (only
  executable site pages, original protection saved + restored) plus the
  JIT-only window as before. Write order unified to tail-first/E9-last
  everywhere (was E9-first; boot can't tell, live racing fetches can).
  New `live` param on `jsi_fast_scan_patch`/`_append` (`_ex`/boot pass 0).
  Untested in HW: needs rebuild + the same `autotest-ab-deferred.bat`.
- **Parked codebp run 0: CLEAN** (`game-ab-parked-codebp-47e62e.log`, 4197
  lines, manual close at ~92 s): exactly one `watch: bp #1` at t=1093 ms
  (boot, `rdi=0x8bf0f1840`), zero hits at teardown, 105-frame video +
  `AvPlayerClose` survived, 60 fps locked, 0 FAULT. So in parked, `0x47e62e`
  runs once at boot and never in the teardown — the fast/parked divergence is
  flow/ordering (the husk path is only walked in fast), not object timing.

## Unreleased (reviewer corrections: C4 refutes the video-thread hypothesis; v15: nullfix + deferred + parked codebp)

- **Correction accepted (C4 read was backwards)**: the hypothesis was "the
  trigger is the accelerated video thread", so C4 (teardown cluster
  `0x47b120` + defaults on the fault path, 39 inline) crashing 0/2 with the
  byte-identical signature REFUTES it instead of supporting it. "Timing always
  wins" does not follow (only that exclusion is insufficient); the observed
  pattern (C1 falls, C4 falls, C2 clean) is neither single-site nor
  single-thread, and the exposure cause stays unidentified. "Dose-response" is
  a label, not a mechanism. Real-hardware paradox recorded: a faster machine
  never crashes, unexplained.
- **Wording downgraded (accepted)**: "exonerated x4" is excessive — the
  differential battery references `jsi_emulate` itself, never silicon, and
  nothing proves the in-situ patch. Adopted everywhere: "no observed defect".
  "Game bug" stays plausible, not a conclusion. Open note: boot-time JIT
  regions of `jsi_fast_patch_lzcnt` and `jsi_fast_patch_hot` both start at
  `jit+0` — verify no overlap before trusting combined numbers (empirically
  harmless: builds boot, run, and stay differential-green).
- **VEH husk fixup (reviewer: no trampoline), `JSTARS_NULLFIX=1` (opt-in,
  tied to `JSTARS_LZCNT_FASTPATH`)**: on a read fault at `image+0x222f5`
  (default list also `0x22320`; explicit `JSTARS_NULLFIX=0xRVA,...`
  overrides) with `rcx==0` and fault address `< 0x1000`, the VEH handler
  points `rcx` at a static 64 KiB zero page and continues, so the faulting
  instruction re-runs adding zeros; the clamp downstream does the rest. No
  guest byte touched, no flags to preserve, no code cave. Deferred ring log
  (`nullfix: #`, kind 2, first 16 then 1/1024; no stack line). Masking, not a
  fix: the sister site and further husk derefs in the virtual dispatch are
  the diagnostic (if the game reaches the title, the husk was benign).
- **Deferred fast activation (untested middle path)**: `JSTARS_FAST_DEFER_MS`
  and/or `JSTARS_FAST_AFTER_COMPUTE=1` — boot stays fully parked (UD2 fault
  path) and a thread patches the normal fast selection later (upper half of
  the JIT buffer at `JIT+0x8000`, never clobbering boot blocks; tail-first /
  E9-last write order so racing fetches see UD2 or a complete jmp). Dodges
  the intro->title teardown window where the game trips.
- **Parked DR-exec on the callback**: `JSTARS_CODEBP=0x47e62e` with a parked
  build (no rebuild) decides flow vs race — bp after `AvPlayerClose` means
  the object is built on time in parked (difference is ordering), silence
  means the fast path alters the teardown flow.

- **Correction (T1' rejected as stated)**: the parked-vs-C1 table compared
  different phases, so it cannot say the object is "half-built". Parked runs
  the consumer in battle (t~80 s, oneshot, healthy object); C1 calls it right
  after `AvPlayerClose` in the intro->title transition, where parked never
  calls it. T1 stands and is reinforced: C1 calls the consumer in a game state
  parked never reaches, so the divergence is upstream flow/state, not the
  construction of one object. `[rdi]=0xe000c000` in C1 reads as an rdi pointing
  at non-object memory (and in C1 `r8==rdi`). `[rdi+0x40]=0` in C1 is compatible
  with reading a hole of the zeroed buffer bulk-inited at `0x47ec45`, not only
  with an unfilled object. Wording adopted everywhere: "compute not refuted;
  no observed value divergence" (the read and the battery compare the block
  against the same `jsi_emulate` model; T1/T1' never exonerate compute, and the
  consumer is called from a cluster that executes LZCNT just before).
- **Probe fixes**: `watch: bp #` now prints `r8=` too (compare bp-vs-bp: the C1
  bp at `0x222f1` sits mid-function after pushes, so its stack top is a saved
  register; the parked print at `0x222b0` entry showed the ret — same-site
  comparison is parked `0x222f1` vs C1 `0x222f1`); the watch stack grows from 4
  to 12 slots (the C1 caller lives at `stack[5]=0x47da60` /
  `stack[11]=0x47e7cc`, unreachable with 4); the deferred logger prints the
  first 16 hits in full (was 8) before 1/1024 sampling.
- **Dual data watchpoint**: `JSTARS_WATCH_ADDR2=0x...` arms a second DR slot
  (same `MODE`) alongside `JSTARS_WATCH_ADDR`; slot map is now
  data 0..ndata-1 then exec sites; VEH attributes each B-bit through that map,
  captures the firing address per hit (`addr=`), re-arms only data slots on BS,
  and the watchdog/init logs both addresses. Intended C1 run (deterministic
  `0x8bf0e3de8` across runs): `WATCH_ADDR=[rdi]` + `WATCH_ADDR2=[rdi+0x40]`,
  `MODE=w`, `ONESHOT` unset (log-and-continue, no oneshot), first ~16 hits with
  rip+12-slot stack: names who wrote `0xe000c000` and when, and whether `+0x40`
  only ever sees the bulk-zero.
- **VEH side-effects audit (free, from sources)**: besides emulating, each
  parked fault pays a kernel exception round-trip on the faulting thread
  (dispatch writes CONTEXT+record below rsp), one `ReadProcessMemory` for the
  fault bytes, decode+emulate, a throttled `rt_logf` (first 8 then 1/1024:
  `clock_gettime` + format + stderr/file write + flush each logged line), two
  `InterlockedIncrement`, and for watch hits `SetEvent` + logger-thread wakeup;
  the watchdog sweeps every 500 ms with `SuspendThread`/`Get`/`Set`/`Resume` per
  new thread. No locks, no yield, no guest-clock/timer advance and no logger
  sync inside the fault path itself — but at ~100k faults/s the path is ~100k
  thread-descheduling points/s, which is the remaining shape the dose-response
  is compatible with once the fast path removes them.
- **Order (reviewer)**: hunt the caller and the state/condition, not the
  constructor. Next: (1) static, no rebuild — check whether `0x47da60` follows
  a call to `0x222b0`/`0x54d40`/`0x54d98` and read `0x47da00-0x47da70` (hot site
  `0x47da1b` sits just before, so the caller is the same LZCNT-heavy cluster;
  if `esi` is a bit index the cluster likely iterates a mask and calls the
  consumer per bit); (2) the C1 dual write-watch above; (3) only what the C1
  caller demands. Parked `0x68d57` stays parked (other phase, less signal).
  New bat: `scratch/autotest-ab-c1-writewatch.bat`.

## Unreleased (second opinion v13: DR-execute codebp replaces the retired INT3 probe)

- **Finding (hunt step 2 closed as T1)**: the `0x222f1/0x222b0` consumer never
  executes in parked (intro + video + AvPlayerClose + battle entry, 2 codebp
  runs, logger proven alive by the init-zero data hit); the watched field is
  only ever init-zeroed (heap alias across runs). The two battle-entry wedges
  correlate with the INT3 probe's presence (0xCC patch + post-protect RWX page
  reopen) and never with a hit; a plain parked run plays 30 s of real battle
  through its own 76-pipeline compile storm and exits clean. The INT3 codebp is
  retired (it is also unproven as a probe: it never fired anywhere, so a
  positive control is still owed).
- **Fix**: `JSTARS_CODEBP=RVA,...` now arms DRn EXECUTE breakpoints (RW=00)
  through the existing watchdog sweep (present + future threads, 500 ms; no
  thread-start hook, no self-suspend, no debugger-DR clobbering): no guest
  byte touched, no page reopened. Stable slot map (data watch = slot 0 when
  armed, site j -> next slot); sites past DR3 stay unarmed (init logs it);
  global oneshot per site (a thread armed before the fire may still report
  once). VEH attributes every set B-bit through the same map, ignores foreign
  DRs, keeps the deferred ring logger and the `"watch: bp #"` line (addr = the
  firing site). `os_codebp_add(host)` drops the `orig` byte; the loader only
  validates the X segment and registers (the RWX codebp-page block is gone;
  the gate's own 4 live pages are untouched).
- **Protocol owed (reviewer v13)**: (1) C1 + `CODEBP=0x222f1` must print
  `"watch: bp #"` just before the usual `0x222f5` crash (positive control;
  silence = blind probe, T1 unproven); (2) parked + both sites, full session
  with combat (extends T1 past battle entry); (3) 2 plain-battle replicas
  (freeze label needs n>1); then import-count diffs (`--sample-threads` +
  `--count-imports`, parked vs C1) and a control slice up from `0x54d40/0x54d98`.

## Unreleased (second opinion v11: red-zone suspect in the LZCNT inline block)

- **Finding**: `jsi_fast_build_lzcnt` canonicalized the undefined flags with a
  bare `pushfq`/`popfq` on the game's stack (writes `[rsp-8]` in place), while
  the game's PS4 (SysV) leaf functions may keep live locals in the red zone
  below rsp. The BMI1 builder in the same file already steps over it
  (`lea rsp,[rsp-136]`); the LZCNT builder never did. A hot site (C1
  `0x47b120`, ~50% of faults) would clobber its own leaf's locals on every
  execution — which explains the dose-response curve just as well as timing
  (both scale with inline count), and the value/flags differential is blind
  to it (it never poisons `[rsp-128,0)`). Not yet proven causal: the C1-wrap
  rerun below decides.
- **Fix (opt-in fast path only; parked default untouched)**:
  `lea rsp,[rsp-128]` after the memory load + `lea rsp,[rsp+128]` before the
  final jump (both flag-neutral; the load runs first on the original rsp so
  rsp-relative addressing keeps working; `dst==rsp` is now rejected like in
  the BMI builder). Battery rev `2026-11-28l` (exact-bytes test updated for
  the wrap, new rsp-dst-reject + spin-build checks, spin exec spot-check of
  site `0x47d819` vs the emulator).
- **Test-only fix (rev `2026-11-28l`, no emitter change)**: the six new
  exact-bytes checks assumed a 7-byte step-over, but
  `lea rsp,[rsp+/-128]` needs a SIB byte (rsp base) + disp32 = 8 bytes each
  (the older checks used `sizeof wrap`/`sizeof restore` and were already
  right). All six offsets corrected (TZCNT +8, 16-bit +8, spin length
  67 -> 69, spin loop at `out+8`); the spin `jnz` expectation corrected to
  -5 (`0xFB`: dec is 3 B + jnz is 2 B back to the dec start), which is what
  the builder emits and what the green spin-exec run executes.
- **`JSTARS_LZCNT_SPIN=N`** (diagnosis): N `dec/jnz` iterations on a scratch
  register that is neither source nor destination, after the step-over. Same
  block plus a calibrated delay (~2-3 cycles/iter; 8000 ~= one fault at
  3.4 GHz). Kept out of the default build path (only when the operator sets it).
- **`JSTARS_BENCH_ISA=1`** (`--selftest-host`): end-to-end ns/fault
  microbenchmark (a real UD2 trap through VEH/SIGILL vs the inline block vs
  `jsi_emulate`, best of 3 rounds), to size the 0.5–1.3 cores claim with a
  measured number instead of a correlation.
- **Crash-handler recheck**: on any fatal FAULT the handler now waits 50 ms
  and re-reads the faulting address (`recheck after 50ms` line). Non-null on
  recheck = another thread published it late (race confirmed); still
  null/garbage = corrupt data. Free diagnosis inside the next crash log.
- **Experiment order** (one rebuild, then user runs; deployment is Windows,
  so the Linux signal red-zone-skip argument does not transfer — but the
  guest-level hazard, PS4 SysV code + stub writing `[rsp-8]`, is
  host-OS-independent):
  1. static scan, no rebuild: `step_finder.py <carpeta-juego> --containing 0x47b120`
     (function anchor), then `dump_range.py <carpeta-juego> --range <FNSTART>,0x400`
     and look for `[rsp-N]`/`[rbp-N]` accesses with N<=128 plus leaf shape
     (no `sub rsp`, no calls). Red zone live at the site = suspect confirmed statically.
  2. rerun C1 (`autotest-ab-c1-only47b120.bat`, SKIP all-but-`0x47b120`) on this
     build, 2-3x to 90 s: clean every time = red-zone bug confirmed (same mass,
     safe stack); crash with the same `0x222f5` signature = bug theory dead.
  3. only if (2) still crashes: C1 + `JSTARS_LZCNT_SPIN=8000`
     (`autotest-ab-c1-spin.bat`): crash disappears = timing component real;
     persists = neither stack nor timing, back to data corruption.
  4. the next crash log already carries the 50 ms recheck (see above).
  Other candidates answered in code: no shared scratch (the block touches only
  D/S/`[rsp]`); upper halves ARE randomized in the battery (canary + full
  64-bit compare, incl. 16-bit preservation); RIP-relative rejected at parse;
  rsp-relative addressing audited (load-first ordering); the pushfq/pop window
  holds no faulting instruction, so a signal landing inside it has nothing to
  corrupt. The `cmp`-trick alternative (drop pushfq) was rejected: it leaves
  SF/PF/AF path-dependent (AF residue is CPU-dependent on the xor path), which
  would break the 6-flag battery that cost 6 hardware bugs; the step-over
  keeps every checked byte identical except the 14 wrap bytes.
- **Reviewer round v11b (accepted): red zone discarded, "TIMING" downgraded.**
  (1) Third confirmation path: on Windows the exception dispatch itself runs on
  the faulting thread's stack (our VEH installs no stack switch), so every
  fault in the parked build already writes CONTEXT+record deep below rsp —
  parked clean xN independently confirms no inline site relies on a live red
  zone. (2) Caller gap closed: `call` pushes the return address at `[rsp-8]`,
  so a caller cannot keep anything live below rsp across the call; only the
  leaf's own red zone counts (scanned: none). (3) CORRECTION: the 50 ms recheck
  is vacuous for NULL+offset faults (it re-reads the null page, never
  readable); "still null" proves nothing there — the informative read would be
  the SOURCE field feeding the null register. (4) SPIN reading corrected: a
  fault-cost delay does not move C1 toward parked, so duration alone does not
  explain it; what the fault path has and SPIN lacks is the trap shape (VEH
  round-trip with descheduling) — "dose-response" stays a label, not a
  demonstrated mechanism.
- **Reviewer round v12 (accepted): prescription confirmed, wording corrected,
  empty-block rejected, producer-hunt ordered.** (1) Parked permanent on
  i7-3770 confirmed; fast path stays opt-in instrumentation. (2) The
  empty-block control as proposed proves nothing (skipping the LZCNT leaves
  stale dst/flags, so a crash is uninterpretable and a clean run nearly
  impossible): superseded by (a) hunting the PRODUCER without touching the
  emitter — backward slice of rcx at `0x222f5` (`tools/re/rcx_slice.py`), then
  guarding the producer field in a parked build to log the writer — and
  (b) only if that fails, a trap-less block with emulator semantics. (3) Audit
  of the patch mechanics and the 0x6B/0xF7 masks accepted as correct; the live
  gap is fault-vs-fast semantic differences the battery cannot see (it
  compares the block against `jsi_emulate` itself, never against native
  silicon): undefined flags and dst upper half — both now verified identical
  in source (`jsi_emulate` forces SF/OF/AF/PF to 0 exactly like the block;
  `write_dst` preserves (16-bit) / zeroes (32-bit) exactly like the block;
  the battery checks both sides including the 16-bit canary uppers). Residual
  caveat: block==emulator is proven, block==silicon is not (never executed on
  LZCNT-capable hardware). (4) Affinity reading: weakened, not discarded
  (single-core can make order MORE deterministic). Wording adopted: cause
  unidentified; the fast path produces a deterministic state where some
  structure stays unfilled; red zone discarded; thread race weakened.
  Results: affinity C1 single-core crashed IDENTICALLY (8th repro); parked +
  delay 200 ran 126 s clean (weak control, proves nothing).
- **`JSTARS_THREAD_DELAY_MS=N`** (positive control, one iteration): every new
  guest thread whose name lacks "video" sleeps N ms at start (log line proves
  engagement), so the video thread runs first. Run it on the PARKED build (no
  inline at all): same `0x222f5` signature = game race exposed by timing
  distribution, codegen definitively off the hook. Clean = weak control,
  proves nothing (a startup shift may not survive to the transition).
- **Affinity control (no code, current build):**
  `autotest-ab-c1-affinity.bat` (C1 under `start /affinity 1`): crash gone or
  shifted = scheduling dependence; identical = data/codegen-bug gains weight.
  Note: the PS4 pins game threads to cores; this runtime replicates neither
  affinity nor priorities — plausible reason the race only shows here.
- **Order now:** (a) affinity test on the current exe; (b) rebuild with this
  ZIP, parked + `JSTARS_THREAD_DELAY_MS=200` (`autotest-ab-parked-threaddelay.bat`);
  (c) then close parked-permanent (wording above). If the positive control
  fails to reproduce, the 16-bit-form/JIT-placement codegen-bug branch stays open.
- **Producer hunt (reviewer step 2): `JSTARS_WATCH_ADDR=0x...` + `JSTARS_WATCH_MODE=w|rw`.**
  Hardware data watchpoint (DR0, 8 bytes, Windows-only) armed on every thread
  by a watchdog thread (SuspendThread + SetThreadContext; debug registers are
  ring-0, never set from the thread itself; dead TIDs pruned since Windows
  reuses thread IDs). VEH handles EXCEPTION_SINGLE_STEP: DR0 hit (Dr6.B0) logs
  accessor RIP + regs + 4 stack slots and the current qword, then single-steps
  the access with TF and re-arms on the BS trap (per-thread DR state: no
  cross-thread gap). Deviation from PAGE_GUARD: a guard page faults on every
  access to the whole 4 KiB (hot heap page = re-arm storm); DR is byte-precise
  and free until it fires. First 8 hits in full, then 1/1024 + total. Default
  `rw` (the known consumer read firing validates the address in that build);
  `w` = writes only. No-op when unset; Linux logs once and ignores it.
  Slice result (`tools/re/rcx_slice.py` on the crash): `mov rcx,[rdi+0x40]` at
  `0x222f1` with no null check; rdi walks 0x20-byte structs (`lea rdi+0x20`);
  consumer fn `0x222b0` (+ sibling `0x22320` for `[rdi+0x68]`), guarded by
  `bt/jb` (skip when the bit is set); callers `0x54d40/0x54d98`; window has no
  LZCNT (producer is upstream). `autotest-ab-parked-watch.bat`: parked +
  `WATCH_ADDR=0x08bf0e3e28` (rdi+0x40 from the crash regs).

## Unreleased (game-26 boot crash diagnosis: fast-path kill switch + site trace)

- **Boot crash at `eboot.bin+0x622f2` (new in the optimization build, game-26)**:
  `mov [rdi+0x84],ecx` with `rdi=0` in `sp_game_server_video_thread` ~1 s after start
  (rev 28h ran 336 s in game-25, so the regression is in the optimization package; the only
  behavior change there is the LZCNT inline fast path, 41 sites). Two diagnosis aids, both
  logging-only unless enabled:
  - `JSTARS_NO_LZCNT_FASTPATH=1` (`jsi_fast_patch_lzcnt`): skips the inline rewrite; the UD2
    rewrite still runs, i.e. exact rev-28h behavior (all LZCNT/TZCNT through the fault
    handler). Logs one confirmation line so the log proves the switch engaged. If the game
    boots with it, the fast path is the culprit; if it crashes identically, look elsewhere.
  - `JSTARS_LZCNT_TRACE=1` (`jsi_fast_patch_lzcnt_ex`): logs every scanned site as
    `LZCNT site 0x...: <raw bytes> (len N) -> inline|fault handler` at boot (before any
    game code runs, so a crashing run still produces the full list). From that list the 41
    inlined forms can be classified without guessing.
  - Removed the duplicate second `jsi_fast_patch_lzcnt` call in the loader (it ran after
    the UD2 rewrite, found `0 of 0` sites, and only printed a confusing line).
  - **Execution differential (decisive test)** (`jstars_selftest.c: selftest_lzcnt_exec`,
    runs inside `--selftest-host`): for each of the 41 real inlined sites (exact bytes from
    the trace log) it builds the replacement block, executes it in an RX area
    (ret-terminated wrapper emitted as bytes: movabs setup + block copy + movabs
    result/flag stores + pushfq/pop + ret — no inline asm, position-independent) over a
    battery of 27 input values (0, 1, bit boundaries 31/32/33/63/64/65, 0x80000000,
    all-ones, 64-bit highs, canary in every uninvolved register), and compares value +
    CF/ZF against `jsi_emulate` on identical inputs. If every check passes on hardware,
    the fast path is provably exact and the crash is a timing/init race; the first
    MISMATCH line names the guilty site, input, and both sides. ~1500 new checks.
  - **`JSTARS_LZCNT_SKIP`** (`jsi_fast_patch_lzcnt`): comma-separated image offsets or
    `lo-hi` ranges as printed by the trace (e.g. `0x47d5c0-0x47e400`) that keep the UD2 +
    fault path. Bisect tool for the crash (skip the suspect 0x47d5c0 region first) and
    immediate workaround while the root cause is fixed.
  - **Selftest fix (game-26 hardware run)**: the synthetic TZCNT r64 check expected
    `test rax,rax` / `bsf rdx,rax`, but its own input bytes (`F3 48 0F BC D6`)
    encode `TZCNT rdx,rsi`, which the emitter correctly builds as
    `test rsi,rsi` (`48 85 F6`) + `bsf rdx,rsi` (`48 0F BC D6`). The two FAILs were
    wrong expectations in the test, not an emitter bug (the execution differential
    over the 41 real sites is unaffected).
    Crash fix in the same battery (`0xC0000005` on the first block): the wrapper
    runs as a real call but overwrote the callee-saved registers
    (rbx/rsi/rdi/r12-r15) without restoring them, so optimized callers resumed
    with trashed loop state. The wrapper now pushes the 7 registers on entry
    and pops them (reverse order) before `ret`.
    The battery now logs a `rev 2026-11-28c` marker (so a log proves which
    build ran) plus one `running site X val Y` line before each execution, so
    any crash inside a block leaves the guilty site in the log.
    Real bug found by the battery on hardware (`0xC000001D` on the first block):
    the hand-encoded `pop [r10]` used ModRM `/6` (`41 8F 34 22`), but opcode
    `8F` only allows `/0` — invalid encoding, #UD by design. Fixed to
    `41 8F 04 22` (marker `rev 2026-11-28d`); all other wrapper bytes re-audited
    (`FF /6` push is the valid one, `89 /r`, `83 /6|/1`, `B8+rd`, pushes/pops).
    Table fix (marker `rev 2026-11-28e`): 5 memory rows (`0x47dc70/11/a8/3f/6e`,
    SIB `0x3F` = index rdi) transcribed `idx=-1`, leaving rdi at the canary so
    the block read a wild address (hardware AV on the first of them — the same
    wild-read shape as the game-26 crash hypothesis).
    Bisect result on hardware (no code change needed to test): full fast path
    crashes 3/3 at `eboot.bin+0x622f2`; skipping `0x47d5c0-0x47e400` boots;
    narrowed to the single site `0x47da1b` (SKIP only it: 4/4 boots, skip
    confirmed engaged in the log). Default skip for `0x47da1b` in
    `jsi_lzcnt_skip_init` (40/41 sites stay inline): the block is proven exact,
    the crash is a game init race its speedup wins — workaround, documented. Verified all 41 rows
    against their raw bytes with a field-by-field decoder; the other 36 were
    already correct.
    Combat-entry race (second fast-path timing race, same shape): entering combat
    crashed ~89 s in with a read AV at `eboot.bin+0x222f5` (`rcx=0`), only with
    the fast path on (fastpath-off passes clean). Bisected to `0x47d5c0-0x47d900`
    (3 sites) then pairs: `0x47d819+0x47d81e` boots clean while each single and
    the other two pairs crash — a combined timing effect of exactly this pair.
    Default skips for `0x47d819`/`0x47d81e` added in `jsi_lzcnt_skip_init`
    (38/41 inline now); `0x47d8bc` proven unnecessary and stays inline.

## Unreleased (optimization: LZCNT inline + log gating)

- **LZCNT/TZCNT inline fast path** (`runtime/jstars_isa.c`, `jstars_isa.h`, `jstars_loader.c`):
  game-25 measured ~68k faults/s on Ivy Bridge, ~84% of them LZCNT (11.7M at `0x47b120`
  + 7.1M at `0x47da1b` in one 336 s session). Each fault is a kernel transition plus VEH +
  handler work, so the two hottest counters alone cost an estimated 4-10% of a core on the
  game's threads. New `jsi_fast_build_lzcnt` (test/bsr-or-bsf + xor/test + zero path, exact
  CF/ZF per SDM, memory forms loaded with the original addressing bytes) + scan pass
  `jsi_fast_patch_lzcnt[_ex]` that runs BEFORE the UD2 rewrite (rejected forms fall through
  to UD2 + the fault handler, so this can only remove faults, never break). Same build gate
  as the BMI1 fast path; same `JSTARS_NO_LZCNT_PATCH` A/B switch. Selftest vectors cover the
  exact block bytes, TZCNT/r64 + m32 forms, and all four rejection classes. Expected: faults
  drop ~85% (check `ISA emulate ... emulated so far` first/last over a session).
  Reality check on hardware (game-27, 184 s auto session): the rate barely moved
  (68.7k/s vs 67.6k/s) because one site, `0x47b120`, owns ~53% of all faults and was
  still faulting — the scanner saw it as a 4-byte form at `0x47b121` while the real
  instruction starts at `0x47b120` with a `0x66` prefix (16-bit `lzcnt bp,dx` in a
  set-bit loop, one fault per bit).
- **LZCNT/TZCNT 16-bit form + prefix backwalk** (`runtime/jstars_isa.c`): `0x66` is now
  accepted in `jsi_lzcnt_parse` (16-bit form when REX.W is clear; W still wins), with a
  dedicated 16-bit block (every data op 66-prefixed so the upper half of D is preserved
  exactly like hardware and the emulator's width-16 `write_dst`; xor-15, mov/or-16 in the
  zero path; CF/ZF exact). The scanner walks back over legacy prefix bytes (cap 4,
  `jsi_is_prefix_byte`, never into an already-rewritten region via a `last_end` guard) to
  the true instruction start, so prefixed forms patch from there (skip identity stays
  F3-relative, trace logs both). With `0x47b120` inline, expect faults roughly halved
  (~33k/s: the rest are the 3 race skips + BEXTRs + true 4-byte forms). Battery: 4 new
  16-bit rows (reg/TZCNT/REX-extended/mem, `w=2` with full 64-bit compare so the canary
  upper halves are verified), `lzvals` +0x8000 (16-bit ZF=1 case), synthetic
  scanner-level backwalk test, rev `2026-11-28f`.
- **16-bit zero-path fix** (`runtime/jstars_isa.c`, rev `2026-11-28g`): `a_mov_imm16`
  was missing the `0x66` prefix, so the CPU decoded it as `mov r32,imm32`,
  consuming the next block bytes as immediate (`block=0x40660010` on hardware) and
  clobbering the upper half instead of preserving it. All 25 zero-path checks of
  the 4 new 16-bit rows failed on Ivy Bridge with exactly that signature; every
  nonzero path passed. One-line fix: emit `0x66` inside `a_mov_imm16` (its only
  caller is the `is16` zero path).
- **LZCNT fast path parked by default** (`runtime/jstars_isa.c:jsi_fast_patch_lzcnt`):
  game-28 + skip-b120 + skip-cfull2 all crash at `eboot+0x222f5` (`rcx=0`, video
  thread, right after the intro / at combat entry) with any collective fast-path
  config, while fully slow is clean — flaky multi-site init race (second opinion
  v10: likely global thread interleaving uncovered by removing ~22M VEH faults/s
  as a serialization point, not per-site speed). WARNING: re-enabling
  (`JSTARS_LZCNT_FASTPATH=1`) is known to crash this way; do not re-enable
  without a measured fps A/B first (if 67k faults/s cost no fps, the package
  stays parked). The inline rewriter now only runs with that opt-in (log proves
  it: `parked by default` vs the `N of 61` summary). Default behavior is UD2 +
  fault path as in rev 28h; the 3 default skips (pair 819/81e now annotated as
  probability-reducing, NOT proven), the execution differential and the
  `JSTARS_LZCNT_SKIP`/`JSTARS_LZCNT_TRACE` diagnosis aids are untouched.
- **Undefined-flags canonicalization** (`runtime/jstars_isa.c` block +
  `jsi_emulate`, battery rev `2026-11-28j`, second opinion v10): after LZCNT/TZCNT
  SF/OF/AF/PF are architecturally undefined — the old code leaked residue (block:
  fresh SF/PF/OF from xor/test/or + incoming AF; emulator: all stale incoming),
  so fast and slow paths were observably different in 4 flags. Both sides now
  force them to 0 (block: `pushfq` + `and byte [rsp],0x6B` + `and byte
  [rsp+1],0xF7` + `popfq` at `done`, CF/ZF preserved; emulator: extended mask).
  Discarded as the crash cause (a flags divergence would be deterministic, not
  flaky 3/4), but the battery now checks all 6 flags, closing the question.
- **16-bit row c byte order** (`runtime/jstars_selftest.c`, rev `2026-11-28i`): the
  synthetic REX-extended row was written `{66,41,F3,...}` (REX before F3), which
  `jsi_lzcnt_parse` rejects — and every real REX form in the battery is
  `{F3,REX,0F,...}` (F3 first, matching the game compiler + the observed 64-bit
  sites). Fixed to `{66,F3,41,0F,BD,C8}` (`lzcnt cx,r8w`, canonical prefix order).
  The line-287 build check now logs the case name + `nb/olen/n` so any future
  build failure names its row.
- **Per-submit GPU logging off by default** (`gpu/.../liverpool.cpp`): `SubmitGfx` lines
  (~106/s, each formatted twice + written + flushed) now need `JGPU_TRACE_SUBMITS=1`
  (also `--trace-submits`); the first 6 submits still log + save dcb. The 1/s GPU stats line
  keeps reporting draws/dispatches/flips. Immediate no-rebuild relief already exists:
  `JSTARS_GPU_LOG=warning` silences all gpu info lines on the current build.
- **`--quiet` / `JSTARS_QUIET=1`** (`runtime/jstars_loader.c`, `jstars_input.c`): skips the
  stderr copy and flushes the log file every 128 lines instead of every line; per-transition
  `pad: ... buttons` lines are skipped (summary/fallback/watchdog stay). Fatal paths still
  flush immediately. Answers the console question: with a visible console, conhost processes
  every write (~190 lines/s before this change) and that costs real fps; hidden + file
  redirect removes conhost but keeps formatting + one flush syscall per line; quiet removes
  that too. Expected log volume: ~190/s -> ~10-20/s (with the LZCNT fix).
- **Rejected-site diagnostics** (`jsi_fast_patch`): the first 10 rejected BMI1 sites now log
  their raw bytes at boot (one-time), so the next round can extend the builder to the forms
  the game actually executes (e.g. `BEXTR@0x52cdbc`, 1.6M faults, is on the hot list but was
  rejected for an unknown reason). TraceDraw early-out when `JGPU_TRACE_DRAWS` is unset
  (saves ~40k atomics/s; negligible but free).

## Unreleased (auto fps: design closed, rev 2026-11-28h validated)

- **Auto-fps controller declared closed** (no code changes; second opinion v9, game-25: 336 s,
  exit 0, `--frame-rate auto`): stall-hold + 4-sample rollback fires on both loads
  (`60 flips/s 0 ticks/s, rolled back 4 samples`), no post-load staircase; per-load sequence
  stall -> hold -> snap to ~20 (ramping engine, ~0.5 s) -> snap to 60; 10 scene-change snaps
  clean; sustained battle ticks 34-46 with smooth steering; 10 align fallbacks autorecovered,
  0 watchdogs. Reviewer verdict: accept the intermediate snap-to-20 (real engine ramp, not
  jitter — filtering it would only trade one 0.5 s transient for slower adaptation), keep the
  ~20 s bound, keep the 1.5 % deadband + snap-always-writes, document donwnstream
  `0x7A88C0/4` consumers as a known P2 limitation (no inventory until a symptom points at one).
- **Documented safety semantics (reviewer checks, no behaviour change)**:
  (1) the "discarded first post-stall sample" and the "snap to ~20" are two different samples:
  stall exit with a jump arms `pend=1` and discards that sample, the snap applies on the 2nd
  consecutive jumped sample (250 ms later at 4 Hz) — so the snap to ~20 already is the
  confirmation sample, still showing the ramping engine; (2) at the ~20 s / 80-sample bound the
  hold simply expires and normal tracking resumes from the frozen pre-stall calibration — a
  sustained sub-20 rate then snaps within ~0.5 s (jump > 15/s), so stale calibration is used
  for at most 2 samples, never indefinitely. No history invalidation needed.
- **Remaining pendings (documented, out of scope for the controller)**: future inventory of
  `0x7A88C0/4` consumers if a symptom ever points at one; slow-movie + audio investigations
  stay independent work items.

## Unreleased (auto fps: reviewer Q1–Q3)
- **Stall handling hardened per second opinion** (`runtime/jstars_loader.c`, rev `2026-11-28h`):
  stall-hold bound 3 s → ~20 s (slow disks load longer; no playable scene has engine<20
  with flips alive); on stall entry the calibration rolls back 4 samples (the falling samples
  already contaminate EMA/literals before the threshold trips, else the hold would freeze a
  dirty value); the first post-stall sample is discarded (it straddles the transition) and
  scene jumps > 15/s apply on the 2nd consecutive jumped sample; fade literals rewrite behind
  a 1.5 % deadband (durations are captured at fade start — jitter must not rewrite them
  mid-fade; snap always writes). Cheap control pending (no new build): first-intro speed in
  static `--frame-rate 60` — if fast there too, the stall-initialized-state hypothesis wins.
## Unreleased (auto fps: stall-exit snap)
- **First scene after a load no longer runs fast in `--frame-rate auto`** (`runtime/jstars_loader.c`):
  battle load stalls engine-ticks (~6/s) while flips keep going, and the sampler followed the
  stall down to the floor, so the first character intro ran fast (saturated gate + fast literals)
  until the EMA recovered ~1-2 s later (game-24). Engine-only stalls now hold the calibration
  (up to ~3 s, then a genuinely sustained sub-20 rate is still followed), scene-size jumps
  (> 15/s in one sample) snap the EMA at once, and the sampler runs 4x/s (was 2x/s) to halve
  detection latency. New log lines: `dyn-rate: engine stall (...): holding calibration` and
  `dyn-rate: snap to ... (scene change)`. Rev `2026-11-28g`.
## Unreleased (60 fps input: tap hold)
- **Menu taps no longer die under the 60 fps visual gate** (`runtime/jstars_input.c`): combat reads
  input on the ungated path, but menus hang off the gated visual updater (half rate), so a tap sampled
  on a skipped round could vanish before a menu tick read it (levels/move held fine, selection edges
  died). Live sources now keep a released tap reported for 35 ms (edges unchanged: a single 0->1 and
  1->0, no double-fire; holds release cleanly); scripted test input is untouched. Also logs pad
  reads/s every ~10 s as a polling-model diagnostic.
## Unreleased (movies: optional FFmpeg backend)

- **Movies can now play instead of being skipped** (`runtime/jstars_avplayer.c`, `docs/MOVIES.md`).
  `libSceAvPlayer` was a diagnostic stub (`StreamCount` 0, `IsActive` false: the game treated every
  movie as finished) because no decoder existed. The player now has two build modes: without
  `JSTARS_HAS_FFMPEG` it is the same stub as before; with it (FFmpeg shared libs) it demuxes and
  decodes for real (NV12 video via `GetVideoData[Ex]`, S16 PCM via `GetAudioData`, PLAY/PAUSE/STOP
  events, looping, seek), following fpPS4's open-source AvPlayer as reference. New: `InitEx`,
  `PostInit`, `AddSourceEx`, `GetStreamInfo`, `DisableStream`, `GetVideoData`, `GetAudioData`,
  `Pause`, `Resume`, `CurrentTime`, `JumpToTime`, `SetAvSyncMode`, `SetLogCallback`, plus Sony ABI
  size asserts in `--selftest-host`. Windows one-click: `COMPILAR_WINDOWS.ps1 -ConVideos`
  (downloads the BtbN `win64-lgpl-shared` build, DLLs land next to the exe). Linux:
  `make JSTARS_FFMPEG=1` / `FFMPEG_WIN_DIR=... tools/build_release.sh`. Real on-hardware movie
  playback is not verified yet (needs an FFmpeg build played until a cutscene).

## Unreleased (issue #7: Ivy Bridge / Sandy Bridge illegal instruction)

- **Pre-Haswell CPUs no longer die at `libc.prx+0x2f988`.** The runtime logs the host CPU sets at startup
  (`CPU check: ...`), dumps the 16 faulting bytes plus `rflags` on every `STATUS_ILLEGAL_INSTRUCTION`/`SIGILL`,
  and emulates the faulting Haswell instructions in place: `MOVBE` and BMI1 `ANDN/BEXTR/BLSI/BLSMSK/BLSR`
  (`runtime/jstars_isa.c`, `--cpu-features` prints `CPU: ...`). `LZCNT/TZCNT` cannot be trapped (they run as
  `BSR/BSF` on old CPUs) and are reported as missing for a future static rewrite. Flag semantics match Intel SDM
  as validated in SpartanPort `src/isa_emulate.c`.
- New `--selftest-host` vectors cover the emulator with fixed byte sequences (no host BMI1/MOVBE needed).
  (2026-11-24: fixed after the first Windows run on Ivy Bridge — the VEX length gate rejected
  5-byte register forms, LZCNT/TZCNT used MOVBE's ModRM index, and the MOVBE-load vector
  expected the unswapped value; plus the REX.B `[R13]+disp32` length edge.)

## 0.5.4 playtest preview (pre-release)

- **Smoother frame pacing.** At 60 fps, frames alternated between 16 and 31 ms (Windows' 15.6 ms timer tick): the renderer's frame loop
  slept on a low-resolution timer. The runtime now asks Windows for 1 ms timer resolution and the frame loop uses a high-resolution
  timer. Measured on an RX 9070 XT at 60 fps (5-minute scripted run, menus and a Free Battle; medians of 5-second
  windows): frame time p95 30.6 -> 17.3 ms; p99 31.5 -> 17.4 ms in menus and 31.6 -> 24.1 ms in battle. This also
  helps at 30 fps. The default present mode is Mailbox where the driver offers it (FIFO otherwise).
- **Ultrawide / widescreen (experimental, Settings):** on screens wider than 16:9 the game shows more to the sides (Hor+) instead of
  black bars, with the vertical view unchanged; at 3440x1440 the horizontal field of view goes from 60 to about 76 degrees. The 2D HUD
  and menus are stretched for now. Applied in memory only after checking the game build. `docs/WIDESCREEN.md`.
- **Fullscreen (Settings):** borderless fullscreen on the monitor. Alt+Enter or F11 switches between fullscreen and the window.
- **Smooth pacing on high-refresh monitors (Settings, on by default, fullscreen only):** at 144/165/175 Hz without variable refresh,
  30/60 fps frames stay on screen for uneven times, which looks like stutter even at a steady 60 fps. In fullscreen the monitor now
  runs at 120 Hz (a multiple of 60) while the game plays, and goes back to its normal rate when you leave fullscreen or close the
  game. The game log names the display mode.
- **AMD FSR 1 upscaling (Settings, on by default):** the game's 1280x720 frame is upscaled with FSR 1 (EASU) and sharpened (RCAS)
  instead of bilinear scaling. FSR 4 and frame generation need motion vectors, which the game does not render (ongoing work).
- **Shader cache:** shaders and pipelines compiled while playing are saved (`%LOCALAPPDATA%\JStarsReborn\shader-cache`) and rebuilt
  when the game starts next time, instead of being compiled the first time an effect appears in battle (each was a 30-160 ms hitch).
  The first session with a new version still compiles as it goes. The cache of an older version is removed automatically.
- A minimized game no longer slows down (an extra 8 ms wait per dropped frame made it run at ~44 fps).
- **PlayStation controllers without DS4Windows or Steam Input:** DualSense, DualSense Edge and DualShock 4 over USB or Bluetooth are
  read directly, including analog triggers, the touchpad click and rumble (contributed by CLAIREANDLEON, PR #5; tested with a DualSense
  over USB; Bluetooth and DualShock 4 not yet confirmed on hardware). XInput pads and the keyboard work as before.
- **Diagnostic reports** (Troubleshooting > Create diagnostic report) keep the start of each game log (GPU and driver details), record
  the 60 fps / fullscreen / ultrawide settings of each run, and also remove game-folder paths, a custom player name and friends' room
  addresses. Play sessions now log frame timing every 5 seconds.
- **Known issue:** motion can still look uneven at times (single missed refreshes; a few pipelines still compile in battle).
  Tracked in issue #6 (https://github.com/Dopam3an/JStarsReborn/issues/6).
- Launcher 0.5.4: "Fullscreen" and "Ultrawide / widescreen" settings.

## 0.5.3 playtest preview (pre-release)

- **Launcher: new Saves page.** Import a save (a SAVE-DATA.DAT, or a folder that contains one: another JStarsReborn install, a shadPS4
  user folder, a decrypted PS4 save), **Unlock every character** (all characters unlocked and owned, J-Points 999,999), and restore any
  earlier save. Every change backs up the current save first (`%LOCALAPPDATA%\JStarsReborn\save-backups`). The save is checked (size and
  checksum) before it is used; encrypted PS4 saves are recognised and explained. Read-only saves (copied from a USB stick or a ZIP) work.
- The save format (checksum, character and J-Point offsets) is from CLAIREANDLEON's save editor (`tools/save_editor`, PR #3), checked
  against saves the game wrote in our test runs.
- Runtime unchanged from 0.5.2 apart from its version number.


## 0.5.2 playtest preview (pre-release)

From the 0.5.1 playtest reports (recomplauncher.com):
- **Online:** the second player's game no longer stops when Search for a Room finds the host's room (`sceNpMatching2SignalingGetPingInfo`
  was missing). Joining a room is still not implemented, so a match between two players cannot start yet.
- **Audio:** the sound feed now runs with Windows' real-time audio scheduling (MMCSS "Pro Audio") and refills 20 ms after a dropout instead
  of resuming with tiny gaps. This targets the "choppy/scratchy" reports. It could not be reproduced on our test PC (0 underruns before
  and after), so it is unconfirmed.
- **Errors the game reports:** the system error dialog is implemented (logged; no on-screen popup), so a sign-in or network error returns
  to the menu instead of stopping the game.
- **60 fps (experimental, Settings):** the game's own engine rate set to 60 plus its six fixed 30 Hz timing constants, applied in memory
  only after checking the game build. Battle speed is correct at 60. Some animations or effects may still run at the wrong speed; please
  report them. 120 fps is not supported (the game's timers cannot run exactly at 120); the planned route is 60 fps plus frame generation.
- Launcher 0.5.2: new "60 fps (experimental)" setting.


## 0.5.1 playtest preview (pre-release; online still in testing)

- Online is peer-to-peer over the internet, not only the local network: a host's room code (its public address) lets another player
  see its rooms; the launcher opens the two UDP ports with UPnP (or they are forwarded by hand). No server is involved.
- Launcher: new **Online** page (on/off, UPnP, "Get my room code", "Friend's room code"). Opened ports are closed when the launcher exits.
- Runtime: room-directory queries (`--lobby-peer ip[:port]`), answered to the asker's address so they pass the asker's NAT.
- Still missing: joining a room (so no match between two players yet), Rank Match, Quick Match.


## 0.5.0 playtest preview (branch `feature/online-np`; pre-release)

A match between two PCs is **not** possible yet (joining a room is missing); nothing here contacts PlayStation Network. Test results so far are
from one PC.

- `--online`: real UDP sockets for `libSceNet` (console address layout, FreeBSD errno), virtual-port (P2P) multiplexing because the game
  uses socket type 6, `libSceNetCtl` reporting this host's address. Off by default.
- A local signed-in identity, NP state callback, request API, account country/language, WebApi (only the player's own block list is
  answered, locally) and a session-local Score board, so the game's Online Battle path runs instead of stopping.
- Matching2 and Signaling context lifetime, plus Matching2 request IDs and asynchronous response callbacks.
  `sceNpMatching2GetWorldInfoList` returns one local world with the number of rooms heard on the network; the online-j Windows probe reaches the game's
  Online Battle menus. Host tests: 278/0 on Linux and Windows at `711045b`. The probe did not exercise a room request;
  room operations, peer connections and multiplayer remain unverified.
- Native Windows host-runtime build tool (`tools/windows_build/`), verified with llvm-mingw Clang 23.1.4 and 266/0 checks at
  `656e15c`. Native GPU linking still requires a compatible renderer/toolchain; game runs use the existing Linux cross-build.
- `--trace-net`, `--trace-np` (bounded tracing) and `--experiment online-probe` (diagnosis only).
- Fix: closing a P2P socket released neither its queue nor the UDP port.
- Every net/NP import has an audit row; the 0.4.0 socket rows were stale.
- LAN room directory and Friendly Match hosting: Create a Room works and is announced on the local network; Search for a Room lists
  rooms other PCs announce. Joining a room, Rank Match and Quick Match are not implemented yet.
- Launcher: Settings > "Online test features (experimental)" and an optional "Other PC's address". Off by default.

## 0.4.0 — 2026-11-01

**New launcher `JStarsReborn.exe`** around the verified runtime of checkpoint 0.3.0 (build w), which is kept unchanged as the
baseline (`/mnt/user-data/outputs/jstars-0.3.0-package/`, `evidence/windows-gpu-0.3.0/`). The 0.2.2 `JStarsReborn.exe`
(DX12 foundation demo) is not part of this release; its source target is now `JStarsFoundation`.

- Launcher (Win32, per-monitor DPI aware, keyboard navigable): Play (enabled only when the game folder validates and the
  runtime and Vulkan loader are present), Game folder (folder picker, remembered, read-only validation against the
  supported build: CUSA01593 01.02 by eboot/libc/Fios2 SHA-256), Settings (only what the runtime applies: window size,
  sound on/off, volume, keyboard as controller, confirm button, player name), Controls (the real mapping), Troubleshooting
  (latest session logs, log folder, diagnostic report ZIP, delete prepared data, data folder, licenses).
- Normal Play session: the runtime is started directly (no command window, explicit working directory = the session folder,
  quoted paths, UTF-8-safe arguments) with live input only: no `--pad-script`, no `--max-seconds`, no captures, no
  benchmark/diagnostic switches; developer `JSTARS_*` environment variables are removed. One session at a time (single
  launcher instance; a game window found on screen blocks a second start). The process is tracked until it exits; Stop game
  sends a normal close to the game window and asks before ending an unresponsive game. Exit codes are explained in context
  (0 = closed by the player; 3 = unsupported console function, named; 4 = crash; 5/6 = graphics; 7 = test time limit, never
  used by the launcher).
- First-run preparation is now native (`src/prepare`, port of `tools/prepare`): byte-identical `boot-linked.bin` and
  `import-names.tsv` to the Python tools for the same dump (`tools/prepare_native_check.sh`). Prepared data is cached under
  `%LOCALAPPDATA%\JStarsReborn\prepared\` keyed by the input hashes, verified before each use, rebuilt when inputs change,
  written atomically and cancellable.
- Per-user data in `%LOCALAPPDATA%\JStarsReborn`: `launcher.ini`, saves in `user\`, one folder per session in `sessions\`
  (game.log, stdout/stderr, `session.json` with versions, settings, command line, start/end time, exit code and explanation;
  newest 30 kept), `logs\launcher.log`. Data from an earlier version is copied to a `backup-before-launcher-*` folder on
  first start; the 0.2.2 window size is imported, its volume (a test tone) is not.
- Runtime 0.4.0 (`runtime\jstars-runtime.exe`): `--version`, `--volume 0-100`, UTF-8 command line and file opens on Windows;
  live input only while the game window is in the foreground; the active XInput controller is read every frame and empty
  slots are probed every 500 ms (reconnects are picked up, a removed controller is dropped at once); keyboard Esc = OPTIONS,
  I/J/K/L = right stick (in addition to the numpad).
- Renderer: the `Bc5UnormBlock ... Storage is not supported` errors are fixed at their cause (verified with `tools/vkprobe`
  on the RX 9070 XT: the driver rejects storage usage through block-texel views for BC5 and BC6H, accepts it for BC1-4/BC7;
  such images are now created without storage usage). The Vulkan validation message VUID-VkBufferCreateInfo-size-06409 is
  traced: the buffer cache creates 4 GiB sparse arena buffers while this device reports maxBufferSize 2 GiB; it is the
  unchanged upstream shadPS4 design and is **not** fixed in 0.4.0 (see Known issues).

- Launcher polish after testing the packaged copy on Windows: every button is drawn with a clear border and a visible disabled
  state, Enter presses the focused button, the diagnostic-report dialog starts in Documents (it remembers its own folder,
  separately from the game-folder picker) and refuses to save inside the game folder, and choosing the folder one level above
  a dump now names the subfolder that holds the game.

Tests of the packaged copy on the owner's Windows PC, unzipped to `E:\JStarsWork\JStarsReborn 0.4.0\`
(`evidence/windows-launcher-0.4.0/`; launcher release candidates 1 and 2, then the final launcher): first run with
migration backup, automatic default folder, invalid-folder messages, preparation, Play, normal exit, relaunch,
duplicate-launch guard and diagnostic report contents (candidates); settings kept across launcher restarts, Enter on Play,
the report dialog refusing the game folder, a deliberately damaged prepared image (readable "could not start" report, then
Delete prepared data and a clean restart) and a final Play/close (final launcher). The release runtime (sha256 `25bc88b9...`) passed the runner: start-up check exit 3 at
`sceGnmDrawInitDefaultHardwareState200` as before, host self-test 134/0, a 300 s scripted Free Battle with no fault and no
renderer error, and the same run under the validation layer with only VUID-06409 reported.

Known issues (0.4.0):
- **Human play and listening are not confirmed by this project.** In launcher sessions on the owner's PC an XInput controller
  drove the game's own flows (save prompt, menus, a Free Battle to its result screen; about 700 logged transitions), and
  keyboard presses reach the runtime, but keyboard play has not been seen to work end to end (see docs/INPUT.md). Whether it
  plays well, and whether the audio sounds right, is for the owner to confirm. The audio soft limiter only keeps the downmix
  in range; it says nothing about how the game sounds.
- The title screen ignores presses in some phases of its idle cycle (seen with the controller as well); press again a moment
  later.
- Vulkan validation `VUID-VkBufferCreateInfo-size-06409` (two 4 GiB buffer creations per run) is **not fixed**: the vendored buffer cache reserves
  the console address space in 4 GiB sparse arena buffers (`ARENA_PAGE_BITS = 32`, merged arenas can be larger), while the
  RX 9070 XT reports `maxBufferSize` = 2 GiB. The driver creates them anyway and no rendering fault has been traced to it, but it
  is outside the specification; a fix means changing the arena design, which was left for a separate renderer change.
- The System V red-zone risk on Windows page-tracking faults (ADR-006) remains; no symptom has been observed.
- The earlier unexplained crash `ace318` is not explained (it may have been the fixed mutex bug; not established).
- Movies are skipped (no decoder); trophies are an empty set; online/NP features are not available; only CUSA01593 01.02 runs.
- Only the paths exercised so far are covered: title, save prompt, menus, Free Battle and the J-Adventure world map (scripted),
  plus whatever the owner plays. Other modes are untested.
- `stderr.txt` in a session folder repeats `game.log` (the runtime logs to both); the diagnostic report stores it once.
- Ending an unresponsive game (the launcher's confirmation, then TerminateProcess) is implemented but could not be exercised:
  no hang occurred during testing.

## 0.3.0 checkpoint (build w; unpublished, not a release) — 2026-11-01

Execution runtime + shadPS4-derived Vulkan renderer (ADR-006, `gpu/`, pinned shadPS4 b4e7ae77). The verified 0.2.2 checkpoint is preserved outside the repo (`/home/claude/baselines/JStarsReborn-0.2.2/`) and `--stop-at-first-gnm` exits 3 at `0H2vBYbTLHI#libSceGnmDriver` (`eboot.bin+0x45e3a9`) with build w, as in 0.2.2.

**Highest game-execution milestone, observed on Windows 11 hardware (Ryzen 7 9800X3D, RX 9070 XT) from the user's own decrypted dump `E:\CUSA01593` (read-only):** the original game code, with native replacements for the console OS, GPU, audio and input, ran a whole Free Battle: copyright screen, title, the game's own save-data prompt, main menu, character select, stage select, loading, battle intro, a live fight with HUD, K.O., Victory Burst, victory pose, "Fight the battle again?" and the post-match menu, then sat on that menu until the 620 s time limit (18,609 flips, 8.88 M draws, 1.26 M dispatches, exit 7 = `--max-seconds`). Every frame was rendered by the vendored renderer from the game's own command buffers and presented in a window. **All input was scripted test input (`--pad-script`), not a controller or keyboard; a human has not played it.** Evidence: `evidence/windows-gpu-0.3.0/`.

What changed since the 0.2.2 checkpoint:
- Renderer: shadPS4-derived command processor, shader translator and Vulkan renderer linked into the Windows exe (see ADR-006 / `gpu/VENDOR.md` for dependencies, licences and boundaries; local modifications in `gpu/patches/shadps4-local.patch`, 9 files). New this segment: the presenter drops frames while the presentation surface has no size (minimised/hidden window) instead of aborting (one run, 093cfa, had died with a zero-size frame image; the trigger was never proven).
- Input: scripted pad (`--pad-script`, logged as `SCRIPTED TEST INPUT`), XInput and keyboard sources. Only the scripted source has been exercised.
- Audio: the game's CRI ADX2 mixer runs on its own threads; `sceAudioOut*` downmixes the 8-channel float ports to stereo (soft limiter) and plays through WASAPI shared mode; `--dump-audio` writes WAVs. The game's own mix goes above full scale in battle (one input channel up to 2.67, stereo downmix up to ~3.2); the limiter engaged in 66 of 126 five-second windows and ~0.25 % of dumped samples are at full scale. **Nobody has listened to it yet.** Over the 620 s run: 0 device underruns.
- `sceAvPlayer*`: diagnostic stub with the game's observed protocol (**movies are not decoded or shown**). Trophies: an explicitly EMPTY registered set (the trophy pack is encrypted and not read); `sceNpTrophyUnlockTrophy` (first reached in a battle; it stopped run bd7ec2 with exit 3) now answers INVALID_TROPHY_ID with a loud log. Save data mount/create/write works through the game's own flow.
- **Intermittent start-up crash found and fixed.** About 2 % of Windows starts crashed in `free()` (13 of 660 loop starts on builds t and v, exit 4, identical signature). A debug-only guard-page allocator (`runtime/jstars_heapguard.c`, `make jstars-boot-gpu-hg.exe`) located it deterministically: the game's libc writes at `[obj+0x20]` of the object behind every pthread mutex right after `scePthreadMutexInit`, and the host object was 8 bytes on Windows. Mutex/cond/rwlock/attr slots now point at padded blocks. Build w: 0/200 failures (same loop: build v 3/200); the heap-guard build ran the same path 200 times and a 60 s game run (1,799 flips) without a trap. The earlier unexplained crash `ace318` (run folder kept) may have been the same bug; this is **not** established.
- Diagnostics: faulting thread name and host return addresses with module+offset; first-call tracing of every import (NID, name, library, who implements it, audit status, caller, first argument); per-thread import counts; WASAPI/AudioOut level meter; `--no-audio`, `--dump-audio`, `--sample-threads`, `--count-imports`, `--trace-draws`; Vulkan validation layer through the runner (`JSTARS_VK_VALIDATION=1`).
- Runners (`tools/windows_verify/`): `run-gpu.ps1` (unique result folder per run; stdout/stderr/exit code/`COMPLETE.json` for every step even on failure; optional heap-guard steps) and `regress-loop.ps1` (repeated start-up check, keeps the log of every run that does not exit 3). Every run folder is kept.
- Import audit regenerated for this checkpoint (`docs/IMPORT_AUDIT.md/.tsv`): **477 unique import-table entries** — 94 original game-module code, 58 implemented with verified behaviour, 145 partially implemented, 88 diagnostic stubs, 92 unsupported (trap, exit 3, named). The 26,919 relocation records are uses of those 477 entries, not a count of functions. 131 of the 477 were called in the recorded runs.
- Host self-test: 134 checks, 0 failed (Linux, and each Windows runner). Build: four gpu translation units are compiled with clang (mingw GCC 13 internal compiler errors); `jstars_input.c` passes structs by pointer for the same reason.

Known gaps and open items (not claims of completeness):
- A human has not played it: controller/keyboard control is untested; audio has not been listened to; the level/limiter choice is open.
- Movies are skipped. Trophies are an empty set. Online/NP features answer offline or (92 imports) trap if reached; the dialogs, DiscMap, NP requests/commerce are not implemented.
- Renderer: ~70 per battle run `image.cpp:166 Bc5UnormBlock ... Storage not supported` errors (image creation continues; whether any texture is wrong is not checked); the Vulkan validation layer's 4 GiB-buffer VUID is not investigated.
- Windows page-tracking faults in guest leaf functions can in principle clobber the System V red zone (ADR-006); no symptom has been observed in the recorded runs, but the protection does not exist.
- Only the paths exercised so far are covered: title, menus, Free Battle, J-Adventure world map. Other modes, the result/ranking screens beyond the post-match menu, replay, online and mods are untested.
- A persistent user folder across launches (second-launch save load) was not retested with build w.
- No claim of complete decompilation, native performance or full playability is made.

## 0.2.2 — 2026-10-31

- Writable data moved to `%LOCALAPPDATA%\JStarsReborn` (Known Folder API): settings, logs, crash reports, and setup UI reports. A one-time, copy-only migration copies `config\settings.ini` from beside the executable when no per-user settings exist. It never overwrites or deletes either file, and it does not follow links. `--data-dir` still overrides and skips migration.
- The validator now understands SELF containers. It locates the embedded ELF header after the 32-byte SELF header and 32-byte segment entries, reports segment count and how many segments carry the encrypted flag, and states that payloads are never examined. A SELF whose embedded ELF header is unreadable is now a problem instead of a warning. Previously the validator implied that only a plain ELF could be used, which contradicts how upstream PS4 loaders read decrypted SELF dumps.
- Rebuilt `JStarsReborn.exe` and `JStarsSetup.exe` from source with GCC 13 MinGW-w64 (statically linked; only system DLLs). Regenerated `setup-payload.txt`, then `checkpoint-manifest.json`.
- New tests: `paths_tests` (migration), SELF fixtures, and 50,000-input fuzzing of the executable-header inspector.
- Added docs/ADR-005-execution-runtime.md (accepted on the owner's direction: follow the inFAMOUS Second Son PC-port architecture; nothing published).
- **Execution runtime (Linux development harness, `runtime/`, `tools/prepare/`, `tools/boot_smoke.sh`)**. Prepares and links the user's CUSA01593 v01.02 eboot with its bundled libc.prx and libSceFios2.prx into a work store keyed by title, version and eboot hash (the game folder is only read), binds imports (112 host + 94 game-module; 271 trapped), and runs the original code. Observed: both module initializers return 0, the eboot entry point executes, and the game proceeds through system/user/pad/VideoOut/AudioOut setup until the first Gnm call (`sceGnmDrawInitDefaultHardwareState200`), where the loader stops by design. No frame, audio, input or gameplay yet. Not yet run on Windows: the Windows host layer is not written. See `docs/IMPORT_STATUS.md`, `runtime/README.md`, `evidence/execution/`.
- Runtime OS abstraction (`runtime/jstars_os.*`) and a Win32 build (`make jstars-boot.exe`): VirtualAlloc/VirtualProtect, file-mapping backed direct memory, vectored exception handler, `sysv_abi` guest ABI. Under Wine 9 the Windows build reaches the same stop (module initializers return 0, entry point runs, first Gnm call traps). Evidence: `evidence/execution/boot-CUSA01593-01.02-win32-build-under-wine.log`. Host symbol lookup is now by NID computed in the runtime (no dependency on the optional name table). **Also run on Windows 11 hardware** (Ryzen 7 9800X3D, RX 9070 XT): same result natively, plus the 7 native suites (symlink fixtures skipped, error 1314), DX12 clear smoke, XAudio2/XInput init, resize and crash-reporter runs. D3D12 debug-layer run not possible (Graphics Tools feature missing). Evidence in `evidence/windows-hardware/`.
- `supported-versions.tsv`: first entry from observed data (CUSA01593 01.02, `untested`).

## 0.2.1 audit checkpoint — 2026-10-31

Independent audit (PROJECT_AUDIT.md). Rebuilt with a second compiler (GCC 13 MinGW-w64) and ran all native suites under Wine 9.0. Fixed: case-sensitive `Xinput.h` include that blocked cross builds; four misleading-indentation warnings; libstdc++ trailing-separator assumption in two test fixtures; a symlink test that treated an unmaterialized link as real. Confirmed that the symlink-rejection paths have never run against a real link on any host.

Added a portable SHA-256, a strict bounds-checked PARAM.SFO parser, an (empty) supported-build manifest and `JStarsSetup.exe --validate-game` for read-only checks of an already-decrypted dump. Tests use synthetic fixtures with 50,000-input mutation fuzzing under ASan/UBSan (`tools/portable_tests.sh`). Added a crash reporter (JSON with an unwound module+RVA stack plus a minidump; terminates with the original code; logged on next launch) and `--crash-test access|terminate`. No decryption, no game-content execution and no playability claims. The packaged .exe files are still the 0.2 binaries; rebuild to include 0.2.1 code.

## 0.2 native setup — 2026-10-31

Added the native Windows setup menu, PKG source selection/metadata registration, cancellable folder inventory and transaction-based foundation installation with SHA-256 checks. Added new tests and native UI execution evidence. This version does not unpack/decrypt PKG payloads or produce a playable game. Preserved the existing diagnostic runtime and 0.1 archive.

## 0.1 foundation — 2026-10-31

Created a native Windows C++20/CMake project; DX12 device/swapchain/resize/present; XInput normalization and four-slot polling; XAudio2 initialization and procedural tone; bounded fixed-step clock; validated atomic settings; synchronized JSONL diagnostics. Added regression tests and a read-only bounded asset inventory tool. Recorded feasibility, input blockers and an observable-reference protocol.

Fixed during review: missing explicit COM header; startup borderless resize event discarded before renderer update; unchanged resize spuriously marking settings dirty; default VSync config representation; desktop-capped 1440p/4K client dimensions; Windows inventory false file-change rejection from deprecated ctime values.

This checkpoint implements the native foundation only. No original-game functionality, import conversion, mod execution, or dedicated server has been marked complete. Test details and residual limitations are in docs/TEST_REPORT.md. Exact checkpoint files are in checkpoint-manifest.json.
- **Menu input phase-align experiment (JSTARS_PAD_ALIGN)** (`runtime/jstars_input.c` + `runtime/jstars_loader.c`):
  per external review, game-22 kills the sampling theory (taps are visible for several ticks and still miss) and leaves
  model A: the menu's per-tick edge dies when born on a skipped visual tick. The runtime can now freeze the reported pad
  state on dead-phase polls and deliver edges only on live-phase polls (variants 0/1, selected by gate-phase reads of
  VACC = g_vincr_addr-4; fail-open everywhere). Tap hold raised 35 -> 40 ms (one full gated period + margin). Protocol:
  same build, three short menu sessions at 60 fps (off/0/1, 20 isolated taps each). Also resolved two review queries from
  the log: game-21's 0/12 CROSS burst happened during the opening movie (input-ignoring state, not evidence), and the two
  sub-35 ms press durations are a pairing artifact (combo->single transitions, e.g. TRIANGLE+R2 -> TRIANGLE), not a hold
  bypass (2/238, both in battle).
- **Menu input fixed: phase-align variant 1 is now the default** (off/0/1 experiment, three short menu sessions at
  60 fps): variant 0 detected 0/20 taps, variant 1 a perfect 20/20, off the old ~50% — model A confirmed exactly as
  predicted, and the fix ships on by default (unset JSTARS_PAD_ALIGN = variant 1; "off" restores the old behaviour,
  "0"/"1" force a parity for diagnostics). No double-fire possible by construction (single edges, only retimed).
- **Auto fps follow-up: phase-align now predicts the gate outcome** (`runtime/jstars_input.c` + `jstars_loader.c`):
  the off/0/1 experiment proved polls run before the gate, so the current tick fires iff VACC+VINCR >= 65536 — the
  filter now uses that prediction (plus live VINCR via new `rt_gate_vinc()`) instead of the static {0, 0x8000} phases,
  so menu edges land on live ticks under steered increments (--frame-rate auto) too. Sampler thread: twice a second,
  EMA 0.4 (was 1 s / 0.3), VINCR rewritten only on change; 5 s log cadence kept. Docs updated (INPUT.md, experiment auto
  section). Pending hardware test: auto in a heavy battle (dyn-rate lines, 1x speed, menu input, transition warps).
- **Auto fps: fractional literals + fast attack + coherent slow-mo** (game-23: the 59/60 literal flap fired dozens of
  rewrites in menus, and transitions staircased through integer R): the six literals are now exact fractions of the
  measured rate (no rounding steps, no flap), the EMA uses fast attack 0.7 on jumps > 8 ticks/s (scene changes converge
  in ~1 s) with 0.4 smoothing otherwise, and below 30 ticks/s steering follows down (gate saturated, coherent slow
  motion) instead of holding a stale mix. One align fallback seen in 365 s during the steepest plunge (60 -> 30 ticks in
  1.5 s), self-recovered, input fine. Pendiente: hardware retest in heavy battle (no more flap lines expected, smooth
  ramps, uniform slow-mo only under ~30).
