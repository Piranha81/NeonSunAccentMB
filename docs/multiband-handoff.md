# Transient shaper DSP — multiband handoff (M1 audit + 2A + 3 + 3B + 3C)

Single-band splitter. `bands[0]` only; `kMaxBands=4` reserved. 3C adds a
toggleable 2 ms lookahead (feed-forward) + deterministic attack closing.
Public Attack/Sustain IDs/ranges/semantics, UI, analyzer untouched.

## Files / classes
- `dsp/TransientShaper.{h,cpp}` — `neon::accent::dsp::TransientShaper`
  (alias `accent::dsp`); `DetectorConfig`, `BandControls`, `Controls`
  (+`lookaheadEnabled`), `Meters` (+`maxTargetDb/maxSlewDb`, analysis only).
- `dsp/SmoothedValue.h` — `Smoother` one-pole (params, bypass, align).
- `plugin/PluginProcessor.{h,cpp}` — prepare/process/state, `fillControls()`,
  lookahead latency report + toggle re-report. Owns one shaper.
- `plugin/AudioParameters.{h,cpp}` — APVTS layout + stable IDs (v1 schema),
  incl. dormant `lookahead_enabled` (bool, default ON, non-automatable).
- `plugin/SharedState.h` — audio→UI atomics (unchanged in 3C).
- `gui/TransientBox.{h,cpp}` — binds band_0_* + proc-dB glow (display only).
- `tests/` — Catch2: `DspCoreTests`, `TransientValidationHarness`
  (`[validation]`, `[validation2]`, `[validation3]`, `[validation3b]`,
  `[validation3c]`), `ParamLayoutTests` (`accent_param_tests`, isolated).

## Per-block / per-sample flow (3C)
- `processBlock`: analyzer tap (pre-DSP) → `fillControls()` (incl.
  lookahead flag) → latency re-report on toggle → `shaper_.process`
  in place → meters published to `SharedState` atomics.
- Per sample/ch: delay push + full-depth tap; detector on UNDELAYED power
  (fast/ref/slow one-poles) → contrasts vs shared ref (knee 0.5, no cap)
  → exponents atkDb/6, susDb/6 → attack term through peak-hold + 8 ms
  exponential close (sign-aware valley for cuts) → + sustain term →
  × slow+ref silence gates → clamp ±18 dB → 0.5/1.0 ms safety smoother →
  `gainLin` hits delayed AND direct samples; per-channel align crossfade
  (~10 ms) blends the paths (0 = direct/3B, 1 = lookahead); mix → output
  trim → bypass ramp all use the aligned dry. Neutral skips to aligned dry.

## Params (IDs, range, default, unit)
- `band_0_attack`: −15…+15 dB, 0 dB. `band_0_sustain`: −24…+24 dB, 0 dB.
- `band_1..3_*`: same layout, inert. `band_0_enabled`: bool, true.
- `mix`: 0…1, 1. `output`: −24…+12 dB, 0 dB. `bypass`: bool, false.
- `lookahead_enabled`: bool, true, non-automatable, persisted; dormant in
  UI (no editor binds it — grep-verified); future settings-panel toggle.
- `spec_*`: non-automatable display-only settings (unchanged).

## Timing constants (DetectorConfig — single central struct, per-band-ready)
- `lookaheadMs` 2.0 (toggleable, default ON); delay = round(2 ms·sr):
  88/96/192 samples @44.1/48/96 kHz; preallocated per-channel ring.
- fast 0.5/10 ms, ref 10/35 ms, slow 120/350 ms; `attackDecayMs` 8.0;
  knee 0.5 dB (3C spec value — reverts the Step-3 1.0 tuning, see below);
  silence −90…−70 dBFS (slow AND ref level); safety smoother 0.5/1.0 ms
  (no 45 ms release remains); clamp ±18 dB; eps 1e-12; align 10 ms.
- `kParamTimeMs=30` (output/mix; atk/sus linear smoothers retained but
  unused), `kBypassTimeMs=8`. Meter gates: silence 1e-6 lin, eps 0.05 dB.

## Channels / stereo
- Fully independent dual-mono (envelopes, dyn gain, hold, smoothers, delay,
  align state per channel); linking explicitly deferred. Unequal stereo
  stays unequal; dual-mono bit-identical (≤1e-7, asserted neutral+hot).

## Sample-rate init / reset / latency
- `prepare()`: recomputes all one-pole coeffs, sizes delay rings
  (D + maxBlock + 1), resets states; align NOT reset (fresh reads direct;
  owner snaps via `setLookaheadEnabled()`). `reset()`: state clear, align
  and toggle untouched. `latency()` = D when ON, 0 when OFF.
- Plugin reports via `setLatencySamples()` in prepare + on toggle. Hosts
  apply PDC from the reported value (mostly on transport restart; dynamic
  VST3 latency-change notification is future work).

## Bypass behavior
- `bypassLevel` 8 ms ramp vs aligned dry; bypassed forces unshaped path
  (transparent, meters neutral). Disabled band: targets forced 0 dB,
  transparent, meters neutral. mix=0 joins the aligned dry path.

## Step 3 vs 3B vs 3C numbers (+6/−6, 48 kHz maxAbs; neutral exact)
| signal | Step 3 | 3B | 3C OFF |
|---|---|---|---|
| burst | 0.837 | 1.416 | 1.636 |
| kick | 1.082 | 2.636 | 2.921 |
| impulse | 1.596 | 1.007 | 1.060 |
| sine 50 Hz | 0.412 | 0.570 | 0.636 |
| sine 1 kHz | 0.411 | 0.711 | 0.822 |
| silence +12 / tails | 0 | 0 | 0 |
| extremes ±12 | ≤ 8.0 | ≤ 8.0 | ≤ 8.0, maxSlew ≤ ~1 dB/sample |

## 3C validation (Release; 44.1/48/96 kHz agree)
- Align: kick +12 ON gain@peak 17.4/18 dB (97%); 2 ms pre-peak ON 0.0 vs
  OFF 0.8/0.7/0.3 dB — the lookahead head-start, measured.
- Close: step-decay sub-1 dB in ~24.8 ms (8 ms-hold math: ~23 ms ✓);
  kick/snare ringing re-trigger the specified max() hold (1.4/2.4 dB,
  bounded ≤ 4, no runaway) — see deviations.
- Tail (snare +12): onset ×7.6, body +0.19 dB (< 0.5 ✓) both modes.
- Ripple 50 Hz +6/+12: 0.0000 dB pk-pk both modes. 10 kHz +12: finite,
  relPump ~0, maxSlew ≤ 0.8, no chatter.
- Null exact both modes (delayed ref ON); mix=0/bypass join aligned dry.
- Toggle: discontinuity ≈ baseline (1.7e-2 vs 1.7e-2) both directions,
  neutral too. Latency 88/96/192 ON, 0 OFF, updates on toggle.
- Param tests: layout default ON, non-automatable, census 22/15; state
  save/load round-trip preserves OFF.
- CPU: 89.4 ms / 10 s stereo 48 kHz +12/+12 (112× realtime) vs 83.5 ms in
  3B (+7%: delay line + hold max + third envelope). No allocs/locks.

## Findings fixed in-matrix (3C)
- Shared sample-stepped align smoother desynced channels mid-toggle (ch1
  heard ch0's end-of-block blend: 0.12 jump). Fix: per-channel align
  state like every other smoother. Caught by 3c-toggle, proven by
  ch0/ch1 split + mono isolation.
- Knee back to 0.5 per spec (was 1.0 in Step 3): 50 Hz +12/+12 static lift
  returns (+1.3 dB, zero modulation); accepted + documented, sharp pump
  check still guards modulation.
- E2 ±0.5 dB-by-30 ms is unachievable on ringing material under the fixed
  constants (ripple pulses re-trigger per the specified max() rule); proven
  on smooth decay instead (sub-1 dB in 24.8 ms), bounded on kick/snare.

## Deviations from spec drafts
- Hold is sign-aware (valley for cuts); literal max() would pin Attack−6
  at 0 dB and break unchanged semantics + existing tests.
- Silence gate covers slow AND reference level (fixes 3B +18 dB parking);
  no contrast clamp (spec-forbidden).
- 3B sustain-DC/burst tests retargeted to kick-decay/burst-invariance
  (steady material intentionally passes ~dry); E2 as above.
- Persistence verified by real APVTS round-trip test (not just inspection).
- No other deviations. Stereo linking, multiband, oversampling, settings
  panel, visible UI: all confirmed deferred/untouched.

## Build / test (no audio files, no network)
- `cmake --preset release` / `cmake --build --preset release` (VST3 +
  Standalone + `accent_tests` + `accent_param_tests`); `ctest --preset
  release`. Harness: `[validation]`–`[validation3c]` (matrix × 7 settings
  × 3 rates × ON/OFF + toggle/latency/persistence/CPU rows).

## Step 3D — lookahead activation diagnostics & fix (no DSP retuning)

Verdict: **no defect in the activation/latency plumbing**. The DAW symptom
is not reproduced at the unit level: fresh-instance latency, runtime toggle,
persistence, delay-line engagement and impulse alignment all measure exactly
as specified at 44.1/48/96 kHz in both modes. Per the step spec, no DSP,
timing, stereo, multiband, oversampling, UI or APVTS-ID changes were made.
The only code change is a test-harness compile fix (missing `<windows.h>`
in `ProcLatencyTests.cpp`, which blocked `accent_proc_tests` from building);
plus added (never modified) validation coverage: `[validation3d]` (DSP) and
`[latency3d]` (processor). All Step 3/3B/3C thresholds unchanged, all green.

### Part A findings per suspect (code refs are Step 3C working tree)
- A1 PASS — `setLatencySamples()` IS on the normal startup path:
  `plugin/PluginProcessor.cpp:54-55` in `prepareToPlay()` (reads the
  persisted `lookahead_enabled`, snaps the DSP via `setLookaheadEnabled`,
  reports `lookaheadLatencySamples()`). Constructor correctly reports
  nothing (JUCE pattern: host learns latency at/after prepare).
  Toggle re-report lives only in `handleAsyncUpdate()` (`:62-74`, message
  thread), requested from `processBlock` via coalesced
  `triggerAsyncUpdate()` (`:140-141`).
- A2 PASS — `setLatencySamples()` appears exactly twice: `:55` (prepare)
  and `:72` (async handler). `processBlock` (`:96-157`) never calls it
  (grep-verified). No audio-thread listener-lock risk.
- A3 PASS — every `prepareToPlay()` recomputes
  `round(lookaheadMs * 0.001 * sampleRate)` (`:89-94`, `DetectorConfig{}.lookaheadMs`
  = 2.0) and re-reports; DSP `prepare()` recomputes the identical integer
  (`dsp/TransientShaper.cpp:51`). Fresh-instance unit proof: 88/96/192.
- A4 PASS — read fresh every block: `fillControls()` (`:76-87`) loads the
  raw APVTS atomic each call (`>= 0.5f`); DSP latches `c.lookaheadEnabled`
  per block (`TransientShaper.cpp:139`). Defaults agree: APVTS `true`
  (`AudioParameters.cpp:78`), `Controls::lookaheadEnabled=true`
  (`TransientShaper.h:83`), DSP member `lookaheadEnabled_=true` (`:160`).
- A5 PASS (with N/A note) — no JUCE `DelayLine` / `setMaximumDelayInSamples`
  anywhere (grep-verified): the delay is a per-channel `std::vector` ring,
  `delayCap = D + max(maxBlock,1) + 1` (`TransientShaper.cpp:54`), assigned
  in `prepare()` (`:78`) so re-sized on every rate change. Requested tap `D`
  is always `< cap`; no clamp path exists. Black-box proof: impulse peak at
  exactly `100+D` with `maxDiff == 0` at 3 rates × blocks 64/512/2048
  (`[validation3d]`, 86 assertions).
- A6 PASS — delay push + full-depth tap run unconditionally (`:178-195`);
  shaped path blends `delayed*gain` vs `dry*gain` and `dryAlign` comes from
  the same blend (`:280-284`); neutral/mix=0/bypass all collapse to the same
  aligned dry (`:305-319`). End-to-end proof through the real processor:
  `3d-proc-align` peaks at 188/196/292 (= 100+D) exact, residue ~0.
- A7 DOCUMENTED — OFF persisted state reloading as OFF (0 latency) is
  correct and expected (`get/setStateInformation` carry the APVTS value;
  `prepareToPlay` honors it). It must not be mistaken for the
  startup-default bug: fresh instance with NO state loaded is ON (proven at
  all 3 rates). If the DAW session was ever saved while the dev/test hook
  was OFF, the reload stays OFF until toggled back.

### Fix applied (nothing else proved broken)
- `tests/ProcLatencyTests.cpp`: added the missing `<windows.h>` include
  (guarded, `NOMINMAX`/`WIN32_LEAN_AND_MEAN`) — without it
  `accent_proc_tests` fails to compile on Windows (`MSG`/`PeekMessage`
  undeclared), which is how the stale pre-3D binary masked the suite.
  Test-only change; zero DSP/plugin bytes touched (`git diff` shows no
  `dsp/` or `plugin/` deltas from this step).
- No `setLatencySamples`, parameter-wiring, delay-sizing or DSP change:
  not warranted by the evidence ("no defect found" is the deliverable).

### Latency figures (measured, both halves agree)
| rate | ON (`getLatencySamples` / `latency()`) | OFF |
|---|---|---|
| 44.1 kHz | 88 | 0 |
| 48 kHz | 96 | 0 |
| 96 kHz | 192 | 0 |
Fresh ON at all rates, fresh OFF (hook) at all rates, toggle ON→OFF→ON at
all rates, persistence ON/OFF/no-state at all rates: all asserted
(`[proc][latency]` + `[latency3d]`, 101 assertions total, green).

### Toggle click metric (Step 3C test 8, verified to assert BOTH branches)
- DSP branch (`[validation3c]`, max sample-step vs 3× baseline): 44.1 k —
  neutral 1.57e-02 vs 1.58e-02, hot down 1.68e-02 / up 1.73e-02 vs
  1.69e-02; 48 k — 1.45e-02/1.45e-02, down 1.54e-02 / up 1.58e-02 vs
  1.55e-02; 96 k — 7.24e-03/7.27e-03, down 7.74e-03 / up 7.93e-03 vs
  7.77e-03. All ≤ 1.03× baseline (threshold 3×). The same test asserts
  `sh.latency() == D` after the last toggle (DSP branch), while
  `[proc][latency]` asserts `getLatencySamples()` across the toggle
  (host-visible branch) — both exercised, both green.

### Performance / RT safety
- `process()`/`processBlock()`: no alloc, lock, I/O, logging or GUI calls
  (inspection; allocations only in `prepare`/`setStateInformation`/tests).
- CPU: no DSP change ⇒ delta vs pre-fix build is zero by construction.
  Absolute row (this machine, Release): `3bcpu` 10 s stereo 48 kHz +12/+12
  = 126.1 ms (79× realtime); handoff row measured 89.4 ms (112×) on a
  different run — machine variance, not code.
- Regression guard: OFF hot output bit-deterministic across fresh
  instances (`3d-offdet`, `a.L == b.L` exact); with no DSP deltas this
  equals the pre-3D OFF path by construction.

### Part D — manual DAW verification protocol (copy-paste checklist)
1. Fresh track in Reaper, load the **newly built** VST3 (confirm file date;
   stale installs report the old latency). FX-chain PDC readout must show
   **88 @ 44.1 kHz, 96 @ 48 kHz, 192 @ 96 kHz**. Restart transport once
   after load — hosts apply PDC on transport restart.
2. Impulse A/B: render kick/snare through the plugin at 0/0, lookahead ON,
   compare to the source file: perfectly aligned ⇒ PDC active and correct;
   output late by 2 ms ⇒ delay active but latency NOT reported (reopen
   Part A); sample-identical to input ⇒ lookahead branch dead (reopen
   Part A).
3. Toggle OFF (settings hook) ⇒ PDC readout must become 0 after the host
   re-queries latency (transport restart if needed); toggle back ON ⇒
   88/96/192 again.
4. Listening A/B vs references ONLY after steps 1–2 pass, at matched
   output peak. Do not judge sound before the mechanism is proven.
5. If PDC still reads 0 on a fresh track with the fresh binary: check the
   project was not saved with the hook OFF (A7) — fresh track rules this
   out — then capture Reaper version + sample rate and reopen Part A.

## Step 3E — mouse-wheel support on Attack, Sustain, Mix, Output

Branch taken: **minimal custom override** (built-in path unavailable).
Verification showed none of the four controls is a `juce::Slider` — Attack /
Sustain are bespoke `TransientBox` components, Mix / Output are bespoke
`CustomKnob` components, and `grep` finds no `mouseWheelMove` /
`setScrollWheelEnabled` anywhere in `gui/` (the only `juce::Slider` is the
out-of-scope `speedSlider_` in the settings panel). So there was no built-in
wheel behaviour to enable; wheel previously did nothing. Had the controls
been Sliders, their APVTS-interval steps (0.01 dB / 0.01 / 0.1 dB) would have
been an inaudibly tiny per-notch step — a real defect justifying the same
minimal-override outcome.

Change (5 GUI files, nothing else): one shared constant
`Theme::kWheelStepSpan = 1/60` of each parameter's own range
(`gui/AccentLookAndFeel.h`), plus a `mouseWheelMove` override in
`TransientBox` (Attack/Sustain) and `CustomKnob` (Mix/Output) reusing the
exact drag-commit paths (`setDb` / `setValue` → `setValueNotifyingHost`, so
the host sees wheel edits exactly like drags). Semantics mirror
`juce::Slider`: wheel-up increases (with `isReversed` normalisation, so
physical-up always increases), Shift+wheel = fine (×0.1), wheel ignored
while a mouse button is down, duplicate platform events deduped by
`eventTime` (one notch = exactly one step). No focus change; no parent
implements `mouseWheelMove`, and the hover tooltip sits above the control,
so wheel hits only the control under the cursor. Drag, double-click,
APVTS IDs/ranges/defaults, DSP, latency, analyzer, settings panel:
all untouched.

Per-notch steps (span/60; Shift ÷10): Attack 0.5 dB (0.05 fine), Sustain
0.8 dB (0.08 fine), Mix 0.0167 ≈ 1.7% (0.17% fine), Output 0.6 dB
(0.06 fine).

Validation: audio-neutral by construction (no `dsp/` / `plugin/` bytes);
`cmake --build --preset release` clean, zero warnings;
`ctest --preset release` 3/3 green, all 3B/3C/3D thresholds unchanged.

Manual matrix (Reaper, each of the four controls — to be run by the user):
wheel up increases / down decreases one step per notch; Shift+wheel fine;
drag direction/sensitivity unchanged; host undo/automation records the
edit via the same `setValueNotifyingHost` path as drags; wheel on
background/neighbours/tooltip changes nothing.
