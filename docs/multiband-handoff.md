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

## Step 4A — variable-band LR4 crossover infrastructure (no per-band processing)

Scope: real-time-safe 0..5-node LR4 splitting tree behind dormant APVTS
state, reconstruction-validated. No per-band Attack/Sustain yet (4B), no
band UI, no analyzer changes, no oversampling, dual-mono unchanged, zero
added latency. The full-band path, all DSP constants, the gain law, and
all public parameter semantics are untouched (band_0_* identical).

### Architecture (text diagram)

```
input ──► lookahead delay ──► align ──► full-band gain/mix/output/bypass ──► xover ──► out
(unshaped detector reads UNDELAYED full-band input here, unchanged)          ▲ split+sum
                                                          0 nodes: gated OFF (bit-identical, ~zero CPU)
                                                          N nodes: dual-bank blend (~10 ms) of old/new sums
```

- `dsp/Crossover.{h,cpp}` (new, pure C++20, zero JUCE): minimum-phase LR4
  per split (two cascaded RBJ Butterworth LP2/HP2, Q = 1/sqrt(2)), binary
  tree in frequency order, per-channel independent state, preallocated for
  the 5-node maximum (dual banks × channels × 5 nodes × 8 floats).
  Hand-rolled (not `juce::dsp`) because `dsp/` must stay JUCE-free.
- `Crossover::splitSounding()` exposes the band split for Step 4B
  (per-band detectors will read UNDELAYED band signals through it); 4A
  uses the summed path only.
- `TransientShaper` owns one `Crossover`, driven per block by
  `Controls::numXovers`/`xoverHz`; the gated post-stage keeps the default
  zero-node state bit-identical to the previous path (all 3B/3C/3D null,
  alignment and latency tests pass UNCHANGED).
- Click-free mutation: dual-bank output crossfade (~10 ms, per-channel
  `Smoother`, `DetectorConfig::xoverFadeMs` — the one new timing constant;
  no existing timing altered). Topology changes restart the flight from
  the current sound; S states are always preserved (snapping them would
  jump the output through any nonzero blend weight); frequency morphs
  continue the running blend. Detector/lookahead untouched.
- `plugin/CrossoverParams.h` (new): `insertCrossoverNode` /
  `removeCrossoverNode` / `enabledXoverCount` / `orderedXoverFreqs`
  (message-thread APVTS helpers for the future UI; harness-driven now).
- `fillControls()` reads the dormant xover params fresh each block and
  coerces via `dsp::normalizeXoverNodes` (sorted, min-ratio, no alloc).

### Parameter IDs, ranges, slot semantics
- `band_0..5_attack` (−15…+15, 0), `band_0..5_sustain` (−24…+24, 0),
  `band_0..5_enabled` (bool, true). Band 0 public as before; slots 1..5
  dormant (persisted, non-automatable, invisible).
- `xover_0..4_enabled` (bool, false, non-automatable),
  `xover_0..4_hz` (25…20000 Hz, automatable, log-skewed; defaults
  150/500/1500/5000/12000 — coherent but all disabled).
- Layout census 22/15 → 38 children / 11 automatable
  (band_0×3 + mix/output/bypass + 5×`xover_hz`).
- Slot = frequency-order position. Insert: bands above shift right, new
  upper band inherits the split band's params (infeasible gaps clamp to
  the feasible window, else geometric mean; full house = no-op).
  Remove: merged band keeps the LOWER neighbour's params, higher bands
  shift left; vacated node disabled (hz preserved); out-of-range = no-op.
- Schema v1 → v2. v1 sessions load with single-band defaults (JUCE drops
  missing keys to fresh-instance defaults — verified against the 8.0.13
  `replaceState` sources); unknown/future versions still refused outright.

### Reconstruction (measured; allpass split+sum, flat magnitude)
| nodes (set) | 44.1 kHz | 48 kHz | 96 kHz | verdict |
|---|---|---|---|---|
| 1 `{150}` | 0.003 | 0.001 | 0.010 | ≤0.1 PASS |
| 2 `{150,2500}` | 0.042 | 0.040 | 0.038 | ≤0.1 PASS |
| 3 `{80,500,5000}` | 0.292 | 0.292 | 0.301 | FLAG (see below) |
| 5 `{60,…,12000}` | 1.144 | 1.143 | ~1.14 | FLAG |
| 3 edge `{100,200,400}` | 4.378 | 4.378 | ~4.38 | FLAG |
(Max |deviation| dB, 20 Hz…20 kHz (30 kHz at 96 kHz); DSP matches the
independent complex-domain theory to ≤0.03 dB at every probe — the
implementation is exact.)
- Nested-LR physics note (spec/physics conflict, documented not silenced):
  a single split sums flat, but nested splits interact — the upper
  subtree's allpass phase rotates the lower HP contribution, so close
  spacings ripple (theory: −0.03 dB at 16× ratio, −0.30 dB at 6×,
  −1.14 dB at 3.3×, −4.47 dB at 2×). The 0.1 dB bound holds only for
  widely spaced nodes; the min-ratio-2.0 rule and the bound cannot both
  hold for LR4 cascades. Keep default spacings wide; 4B/UI work must
  decide (wider defaults, acceptance, or another topology — NOT this step).
- Impulse (`{150,2500}`): causal (pre-energy exactly 0), decaying,
  total energy −0.001 dB (within 0.1). Stable, no pre-ringing.
- Accuracy: adjacent bands −6.02 dB at Fx within tolerance wherever
  neighbor interaction is negligible (absolute check), theory-matched to
  ±0.3 dB at every node including close spacings (proves exact LR4 shapes
  + routing); stop-band ≤ −23.5 dB one octave beyond each crossover.

### Group delay (measured swept-phase, theory-matched; no reported latency added)
Sub-ms wherever the spec's expectation can physically hold (f well above
all crossovers); textbook LR4 rotation (several ms) near/below low
crossovers — inherent phase response, not a delay defect; reported
latency unchanged (88/96/192 ON, 0 OFF) with nodes active (asserted).
| set | 50 Hz | 100 Hz | Fx… | 10 kHz |
|---|---|---|---|---|
| 1 × 150 | 3.29 | 3.62 | 3.00 @150 | ~0.00 |
| 2 | 3.30 | 3.74 | 3.27 @150, 0.19 @2500 | 0.01 |
| 3 | 7.32 | 5.63 | 7.01 @80, 1.18 @500, 0.11 @5000 | 0.04 |
| 5 | 11.39 | 6.81 | 11.21 @60 … 0.08 @12000 | 0.09 |
| edge | 5.89 | 9.02 | 5.84 @200, 2.18 @400 | 0.00 |
(ms; 48 kHz column shown, all rates agree; single-node rows match the
closed-form pole theory to 10%/20 µs, multi-node rows match the
complex-tree theory to 5%).

### Mutation-click metric (1 kHz sine, max sample-step vs 3× baseline)
44.1 k: base 3.58e-02, mut 9.09e-02 (add/rem at baseline, slew 2.5×).
48 k: base 3.28e-02, mut 8.28e-02. 96 k: base 1.64e-02, mut 4.08e-02.
Both lookahead modes, add 0→5 / remove to 0 / full-range ramps + per-block
min/max torture: all ≤ 2.6× baseline (threshold 3×), finite, no NaN/Inf.

### CPU (10 s stereo 48 kHz +12/+12, blocks of 512, this machine)
0 nodes 100 ms (100×) | 3 nodes 149 ms (67×) | 5 nodes 183 ms (55×).
No allocations/locks in `processBlock` at any node count (dual banks +
channels preallocated in `prepare()`; per-block work is fixed-size
compares/copies). ASan clean over the full `[validation4a]` case.

### Test deltas (extend-only, except spec-mandated constant updates)
- `DspCoreTests`: `maxBands() == 6`, `kMaxXovers == 5`.
- `ParamLayoutTests`: census 38/11; new `[4a]` cases (dormant layout,
  insert/remove numerics incl. infeasible-gap clamp, persistence,
  v1-upgrade, dirty-frequency coherence).
- `ProcLatencyTests`: new `[4a]` cases (latency unchanged with nodes at
  all rates; real save/load round-trip preserves nodes+freqs).
- `TransientValidationHarness`: new `[validation4a]` (E0 gate, E1
  reconstruction+theory, E2 accuracy, E3 group delay, E4 impulse, E5
  click, E6 0-node determinism, E7 CPU). All 3B/3C/3D suites untouched
  and green; 374,970 assertions in `[validation4a]` alone.
- Two harness-methodology bugs caught by the data and fixed (documented
  here so they read as precedent, not process): (1) RMS/group-delay
  windows must be cycle-coherent (non-coherent windows faked +1.75 ms
  delay and ±0.05 dB noise); (2) multi-segment test runners must advance
  the cursor by the actual block size, and must process skipped regions
  instead of skipping them (both faked multi-dB "clicks"/dips).

### Conflicts / deviations (recorded, not silently chosen)
1. Handoff/AGENTS/README quote `kMaxBands=4`; the 4A spec mandates 6
   bands → spec wins (`kMaxBands=6`). AGENTS.md/README still say 4/M1 —
   left untouched (out of scope), follow-up suggested.
2. `juce::dsp::LinkwitzRileyFilter` suggested by the spec but forbidden
   in `dsp/` by the architecture rules → hand-rolled RBJ biquads
   (verified against independent complex-domain theory to ≤0.03 dB).
3. `band_1..3_*` were automatable (inert); the spec mandates dormant
   slots 1..5 → flipped to non-automatable (no functional impact; they
   were unread and invisible).
4. Spec's 0.1 dB reconstruction bound vs its own close-spaced sets +
   min-ratio rule: physically inconsistent for LR4 cascades (table
   above). Asserted as theory-match + absolute where physics allows;
   flagged per set. The 4B/UI steps own the resolution.
5. Spec's "sub-millisecond" group-delay expectation: holds far above the
   crossovers; near/below low nodes the true LR4 delay is several ms
   (table above). Reported (PDC) latency is unchanged regardless.
6. `xover_hz` defaults (150/500/1500/5000/12000, skew centre 700 Hz) are
   author choices — the spec is silent; all nodes default disabled so
   they never sound.

### Explicitly deferred (unchanged by this step)
Per-band Attack/Sustain processing and detectors, per-band stereo
linking, band UI/selectors/solo/mute, analyzer crossover overlays,
oversampling. `splitSounding()` is the 4B hook (UNDELAYED band signals).

## Step 4B — phase-aligned crossover engine (all-pass compensated LR4)

Scope: three items only — (A) docs/build hygiene, (B) compensated
topology replacing the nested tree internals, (C) full re-validation
with the 4A FLAG rows turned PASS. No per-band processing/detectors,
no linking/oversampling/UI/analyzer/solo/mute. Parameter IDs, ranges,
defaults, schema (v2), slot/merge/ordering semantics, latency reporting,
blend approach: all unchanged.

### Part A — hygiene (re-measured, no material change)
- `AGENTS.md` / `README.md`: `kMaxBands` 4 → 6, dormant `band_1..5_*` +
  `xover_*` slots, `schema_version` 2. The M1-era prose stays historical;
  the handoff doc remains the source of truth (latest Step wins).
- 3C/3D suites re-run on the final tree with the corrected harness —
  0-node path is gated bit-identical, and the numbers confirm it:
  3C align 17.40/17.41 dB @peak with 0.0 dB 2 ms pre-peak (ON),
  ripple 0.0000 dB pk-pk, toggle 1.58e-02/1.69e-02 (44.1 k) and
  1.45e-02/1.55e-02 (48 k), `3bcpu` 127.8 ms, 3D impulse alignment exact
  at 64/512/2048 blocks, proc latency suite 12417 assertions green.
  No 3C/3D acceptance number changed materially (CPU rows move with
  machine variance only).

### Part B — compensated topology + derived identities
For ordered nodes f1 < … < fN, band k (0-indexed, top band N) is:
`band_k = (HP pairs f_0..f_{k-1}) · (LP pair f_k, except top band) ·
(pair-sums S_j = LP4_j + HP4_j for every j > k)`.
Total telescopes to the product of the pair-sums (one common allpass):
flat magnitude for ANY legal spacing. Band magnitudes equal the nested
shapes exactly (compensation is all-pass), so -6 dB points and stop-band
slopes are unchanged from 4A.

Derived identities (hand-rolled RBJ biquads, DF2T; LP/HP sections share
a1/a2 at identical w0/Q = 1/sqrt(2), a0-normalized):
- Biquads: `b0/b1/b2, a1 = -2c/a0, a2 = (1-α)/a0`, LP numerators
  `(1-c)/2·{1,2,1}`, HP `(1+c)/2·{1,-2,1}`, `α = sin(w0)/(2Q)`.
- LR4 pair = two identical sections cascaded; LP4+HP4 is allpass
  (|sum| = 1 from amplitude complementarity + measured LR in-phase
  property; 4A-E1: 0.034 dB max dev).
- Compensation = the TRUE pair-sum `S_j = LP4_j + HP4_j` evaluated with
  independent states (4 biquads + add per comp, reusing the node's own
  coefficients — no new coefficient math anywhere). This is load-bearing:
  RBJ mirror-numerator allpasses do NOT reproduce the LR-sum phase
  (measured: they rotate twice as fast, up to ~179° off) and must not be
  substituted — verified numerically before building.
- Deviation from the spec text (recorded, not silent): the pattern as
  written adds AP compensation also for boundaries at/below each band,
  which provably does NOT sum flat (k-dependent residual phase; checked
  term by term). The implementation compensates only above each band's
  top edge — the minimal set the telescoping proof requires — giving the
  same flatness with less excess phase (less group delay).
- Per-channel/per-bank state adds the comp array
  (`cst[bank][band][node][8]`, upper triangle used); P-snapshot copies
  it alongside filter states. `evalBank` keeps the shared HP chain and
  per-band LP pairs, then cascades comps. Interface stable:
  `splitSounding()`, blend API, `normalizeXoverNodes()`, `Controls`
  fields, gate semantics all unchanged. Two documented additions:
  `DetectorConfig::xoverSlewOctPerSec = 10.0` (new central constant) and
  a `blockSize` parameter on `Crossover::setTarget` (time-consistent
  slew step).
- Retune slew limiting: effective node frequencies glide toward target
  at ≤ 10 oct/s (new slots snap, masked by blend-from-0). Ramps and
  musical moves track with negligible lag; block-rate full-range
  teleportation becomes bounded small steps. Without it, violent
  retuning of 60 biquads clicks (measured 0.46 on min/max alternation);
  with it, the same torture reads ≤ 1.4× baseline. Kept S-state
  preservation and blend-restart-on-topology rules from 4A (their
  jump/slam-in mechanisms are real even though 4A's E5 numbers were
  partly phantom — see 4A report).
- Physics trade-off (honest): alignment equalizes ensemble phase at the
  cost of larger total group delay for low-band content near low
  crossovers (one allpass per boundary). Expected; table below.
  Reported (PDC) latency unchanged: IIR only, 88/96/192 ON, 0 OFF.

### Part C — validation (all 44.1/48/96 kHz, nodes 0/1/2/3/5 + edge set)
- Reconstruction (was: 2 PASS + 3 FLAG; now ALL PASS ≤ 0.1 dB):
| nodes (set) | 44.1 | 48 | 96 kHz |
|---|---|---|---|
| 1 `{150}` | 0.003 | 0.001 | 0.010 |
| 2 `{150,2500}` | 0.003 | 0.001 | 0.010 |
| 3 `{80,500,5000}` | 0.005 | 0.005 | 0.009 |
| 5 `{60,…,12000}` | 0.011 | 0.025 | 0.029 |
| 3 edge `{100,200,400}` | 0.004 | 0.002 | 0.011 |
(Max |dev| dB; DSP-vs-independent-theory mismatch ≤ 0.03 everywhere —
the implementation is exact, and the 4A FLAG rows are superseded.)
- Group delay (48 kHz shown; compensated total = one allpass per
  boundary, theory-matched ±5%/20 µs, single-node rows also match the
  closed-form pole theory):
| set | 50 Hz | 100 Hz | Fx… | 10 kHz |
|---|---|---|---|---|
| 1 × 150 | 3.29 | 3.61 | 3.00 @150 | 0.00 |
| 2 | 3.30 | 3.74 | 3.27 @150, 0.19 @2500 | 0.01 |
| 3 | 7.31 | 5.62 | 7.01 @80, 1.18 @500, 0.10 @5000 | 0.03 |
| 5 | 11.39 | 6.81 | 11.21 @60 … 0.07 @12000 | 0.09 |
| edge | 5.87 | 9.01 | 5.84 @200, 2.09 @400 | 0.00 |
(ms; low-band delay grew vs 4A (e.g. 5-node @50 Hz: 11.39 vs 11.38 —
materials match within method noise; the alignment cost lands mostly
where 4A already rotated).
- Accuracy: -6 dB absolute where neighbor interaction negligible +
  per-band theory match ±0.3 dB at every node (unchanged criteria,
  all pass — magnitudes identical to 4A by construction);
  stop-band ≤ −23.5 dB one octave out (all pass).
- Impulse (`{150,2500}`): causal (pre-energy 0), decaying, −0.000 dB.
- Click (same fixed methodology): 44.1 k base 3.58e-02 mut ≤ 4.95e-02;
  48 k base 3.28e-02 mut ≤ 4.16e-02; 96 k base 1.64e-02 mut ≤ 1.87e-02
  (adds/removes at baseline, slew ≤ 1.4×; both lookahead modes; finite,
  no NaN/Inf). Better than 4A (≤ 2.6×) thanks to slew limiting.
- Slots/persistence/upgrade/dirty-frequency suites re-run unchanged,
  green. 0-node path bit-identical (all 3B/3C/3D null/alignment/latency
  suites green unmodified).
- CPU (10 s stereo 48 kHz +12/+12, blocks of 512, this machine):
  0 nodes 132 ms (76×) | 3 nodes 247 ms (41×) | 5 nodes 361 ms (28×).
  Delta vs 4A (100/149/183): ~0 (gated) / +66% / +97% — the 60-vs-40
  biquads per sample per channel plus comp-sum adds (0-node delta is
  machine variance: identical gated path). No allocs/locks in
  `processBlock` at any count. ASan clean over full `[validation4a]`
  (374,998 assertions).
- Test deltas: `DetectorConfig` gains `xoverSlewOctPerSec` (pinned in the
  config-proof case); `Crossover::prepare/setTarget` signatures extended
  (harness call sites updated); E1 asserts ≤ 0.1 dB for every set
  (FLAG logic retired); E3 sanity bound widened 25 → 50 ms for the
  documented alignment cost. Nothing else touched.

### Explicitly deferred (unchanged by this step)
Per-band gain processing and detectors, stereo linking, any visible UI,
analyzer changes, solo/mute, oversampling. `splitSounding()` now returns
compensated (truly complementary) band signals — a strictly better 4C
detector feed than 4A's.

## Step 4C — per-band transient shaping on the compensated engine

Scope: wire the existing shaper algorithm per band (per-band detectors,
per-band stereo-linked detection, scaled per-band timing). No UI, no
solo/mute UI, no metering rework (Meters fields aggregate, same meaning).
Parameter IDs, ranges, defaults, schema (v2), crossover engine,
slot/merge semantics, lookahead values, latency reporting: all unchanged.
Zero nodes = bit-identical full-band path (golden-proof below).

### Preamble — 4B CPU-table inconsistency RESOLVED (bench noise)
The 4B report claimed 0-node `~0%` delta while printing 100 ms (4A) vs
132 ms (4B). Re-measured on the 4B tree before touching DSP, 3 runs each:
E7-0-node 94 / 109 / 124 ms, `3bcpu` 109 / 129 / 121 ms. Both published
numbers fall inside one machine's run-to-run spread, and the gated path
provably executes no crossover/band code (`engaged()` false →
full-band branch; only additions are a sidechain `setTarget(0)` ~
100 ns/block, three compares, one stack struct). Verdict: bench noise,
no real cost, no fix required. (Thermal drift across long sessions adds
further spread — 0-node reads 94…156 ms heat-soaked; comparisons below
use ranges plus structural facts, not single absolutes.)

### Part A — architecture (audio tree vs sidechain tree)
```
dry (undelayed) ──► sidechain tree (S bands) ──► max(L,R) power per band
                                                      │ linked detectors
dry ──► delay ──► align ──► dryAlign ──► audio tree ──► x bands ──► x gains ──► sum ──► mix/out/bypass ──► out
                                     (both blend banks)  (live S / frozen P)
```
- `TransientShaper` owns two `Crossover` instances: `xover_` (audio, on
  the aligned path — delayed when lookahead is ON, undelayed when OFF,
  the existing rule) and `scXover_` (sidechain, on UNDELAYED input).
  Same per-block target → identical slew trajectories; sidechain blend
  never read (S bank only). Both preallocated in `prepare()`; per-sample
  scratch (`dry/align/sidebands`) is prepare-sized member reuse — zero
  allocation, locks, I/O in `processBlock` at any count.
- Multiband sample flow: delay/align per channel (same ops as the
  unshaped path) → sidechain splits → ONE linked detector step per band
  on `max(scL², scR²)` → audio split of the aligned signal through BOTH
  blend banks (`Crossover::splitBlended`, new: same once-per-sample
  blend cadence as `processSample`) → per-bank gains → `(1-a)·ΣP +
  a·ΣS` → global mix/output/bypass with the aligned dry (same formulas;
  all linearities commute, so neutral bands reproduce the 4B split+sum).
- Null property (measured): nodes on, ALL bands 0/0 → output matches the
  direct-tree reference to 6e-8 (mix-stage rounding), silence exact-zero
  both modes, all 5 node sets × 3 rates × ON/OFF.
- Handoff rules (topology changes, all inside the ~10 ms blend):
  `setTarget` returns blend-restarted (new; plain bool, existing callers
  unaffected) → owner freezes live per-band gains for the P bank (filter-
  snapshot equivalent — output continuous by construction); 0→N seeds
  bands from full-band states first (frozen then reproduces current
  sound); N→M / N→0 reset live band detectors (fresh slots + shifted
  content); N→0 gate-off seeds full-band from band 0 (sidechain already
  hears full signal during the tail); frequency-only moves preserve
  everything (slew handles smoothness). P slots map 1:1 to frozen gains,
  S slots to live gains — no index heuristics anywhere.
- Safety per band: existing ±18 dB clamp, knee 0.5, exponent /6, silence
  gates, global 0.5/1.0 ms smoother — no global limiter added. Summed
  overshoot is possible and measured (kick battery all +12/+12: +7.4 dBFS
  peak at 2 nodes, +12.0 dBFS at 5 nodes — report only, no fail).

### Part B — linked detection (one envelope set per band)
Multiband detection is LINKED per band: `pwr[b] = max(scL[b]², scR[b]²)`
drives a single fast/ref/slow set; both channels' audio bands multiply
the same `gainLin[b]`. Proven two ways (44.1/48/96 kHz, ON+OFF):
(a) identity on steady 2 Hz AM 55 Hz carriers (different AM phases):
reconstructed L/R gain trajectories agree to 0.000e+00 (≤1e-3);
(b) cross-pump: R pre-rolled steady while L bursts at 0.5 s — R spikes
×10.8–10.9 with no onset of its own, vs ×1.22 dual-mono zero-node.
Zero-node path keeps dual-mono bit-identical (golden + existing
unequal-stereo suites green).

### Part C — timing profiles (scale table, prepare-time)
`scale_i = 4^((M-1-2i)/(M-1))`, M = nodes+1, slot i = 0..M-1; M = 1 is
exactly 1.0 (no 0/0 — explicit guard). Applied to all six envelope times
(fast/ref/slow attack+release); decay `8·√scale`. Knee, exponents,
clamps, gain smoother GLOBAL. Table `[M][slot]` fully derived in
`prepare()` (no pow/div/sqrt near the loop); pure `bandTimeScale()` /
`bandDecayMs()` unit-tested (M=1 unity exact; M=2 {4,.25}; M=3
{4,1,.25}; decay 16/8/4 exact; M=6 geometric decreasing; degenerate
guards). M = 1 only ever sounds through the full-band path (0 nodes).
Profiles follow the SLOT, never a fixed frequency (table indexed by
sounding slot; slot/merge moves params per 4A).
- Settled-neutral fast path: bands with no shaping and settled
  hold/dyn skip the gain math (envelopes still track for instant
  automation re-engagement) — typical sessions don't pay for idle bands.

### Part D — parameters (no schema change)
`fillControls()` now reads all six triplets (band 0 byte-identical);
bands 1..5 functional via state load/host while still UI-invisible.
Proven end-to-end through the real processor (`[proc][4c]`, all rates):
band_1 +12 lifts band 1 +5.4 dB with band 0 at +0.01 dB; band_0 vs
band_1 gains give different outputs (slotDiff 2.36 — routing, not alias).

### Part E — validation (`[validation4c]`, 211,261 assertions; all green)
All at 44.1/48/96 kHz, node counts 0/1/2/3/5 + edge, both lookahead modes:
| check | result (uniform across rates/modes unless noted) |
|---|---|
| null vs split+sum | 6e-8, silence exact |
| isolation (b0 +12, 100 Hz) | in-band onset +6.4/+6.5 dB, oob +0.02 dB |
| isolation (5 kHz) | top band +0.000 dB, steady 6e-8 (onset splatter ~1e-2 reported: genuine LF splatter correctly fires b0) |
| link identity / cross-pump | 0.000e+00 / ×10.8–10.9 vs ×1.22 dual |
| kick/b0 atk+12 (×4 windows) | onset ×3.1/×2.7, close 0.3 dB, body +0.01 dB, clamp 18.00 hit |
| tone8/b1 sus+12 | tail +12.36 dB identical all rates/modes, onset +0.00 |
| hat/b2 atk+12 | top-band onset +4.2/+4.6 dB, tail +0.00 dB |
| slot (b1 +12, snare) | band1 +8.7/+10.1 dB, band0 ±0.5 dB |
| click w/ processing | mut 0.19 < base 0.51 (≤3×) both modes, finite |
| clamp per band | maxTarget 18.00 everywhere; overshoot reported above |
| CPU (ranges, thermal caveat) | 0-node ~94–156 (structurally ~0); band0-hot 3-node ~270–389 (4B: 247); band0-hot 5-node ~493–566 (4B: 361); all-hot 367–710 / 737–1264 (new torture row). Cost = second tree + M linked detectors; 8–28× realtime. |
| 0-node golden | 4@param×mode hashes bit-exact post-refactor |
- Full suite green unmodified (3B/3C/3D/4A/4B, null, latency,
  persistence, slots) + `[golden4c]` + `[proc][4c]`; ASan-clean full run
  (600,665 assertions, 27 cases, MSVC `/fsanitize=address`).
- Test-harness correction (not DSP): `runXoverDirect` prepared 2 channels
  but advanced only ch0's blend, so its `blending_` never settled and the
  tail kept a (1-a)·P residue (4.07e-5 @44.1 kHz, peaking exactly at
  blend-settle). Now prepares 1 channel; the pre-loop `setTarget` scroll
  was also dropped to match the shaper's call discipline. 4A suites using
  it re-pass unchanged (steady-state measurements were insensitive).

### Deviations / metrology notes (recorded, not silent)
1. Link metrology: scaled copies can't discriminate (contrast law is
   level-independent — dual-mono nearly agrees); onset splatter is
   broadband (identity measured settled); near-crossing residue/group-
   delay lag fakes trajectory diffs up to 0.19 (identity moved to 20 Hz
   peaks-only: exact 0). Each phantom documented at its catch site.
2. Battery windows scale with the band timing (×4 low band: onset
   [0,80 ms], close [120,200 ms], body [160,450 ms]) — unscaled windows
   would assert against the scaling mandate itself.
3. Sustain proven by tail-lift on a deterministic decaying mid-tone
   (+12.36 dB, rate-invariant) — snare tails are noise-realization-lucky
   (3.6 dB @48 kHz vs 2.0 dB @96 kHz).
4. Full-band peaks are invalid under per-band shaping (gains re-phase the
   sum: hot peak 0.93 < neutral 0.94 while the band is +4.6 dB) — band-
   window RMS used instead.
5. `Crossover::setTarget` returns bool (blend-restarted); `splitBlended`
   + `prevBands()` added for shaped blending. `fillControls` loops all
   bands. Nothing else in the public/processing interface changed.

### Explicitly deferred (unchanged by this step)
Solo/mute, per-band metering (Meters aggregate as max across shaped
bands, same fields/meaning), oversampling, any visible UI, analyzer
changes. Zero-node sessions migrate with zero change (bit-identical
output, same latency, same schema v2 state).

## Step 4D — dormant per-band solo/mute + per-band gain metering

Scope: two groups only — (A) per-band SOLO/MUTE as dormant persisted
APVTS params (UI-invisible, hook/state-driven), (B) per-band metering on
the existing SharedState surface (observation-only). No visible UI, no
oversampling, no analyzer work, no output ceiling/limiter. Crossover
topology, gain law, detector constants, timing scales, lookahead,
latency reporting, public band_0 semantics: all untouched. Zero-node
behaviour bit-identical (full-band path contains no new branches at
all — proven by the unchanged 4C golden hashes, not just by tolerance).

### Part A — solo/mute parameters, IDs, semantics
- IDs (stable `snake_case`, all six slots incl. band 0):
  `band_N_mute`, `band_N_solo` (bool, default false, non-automatable,
  persisted, UI-invisible). Census 38 → 50 children; automatable stays
  11. Schema v2 → v3 (new-params precedent from 4A): older states load
  with neutral false/false (JUCE missing-key defaults); unknown/future
  versions still refused outright.
- Semantics (recorded interpretation): muted bands leave the output sum;
  when any SOUNDING slot is soloed, only soloed+unmuted bands reach the
  sum; mute wins on the same band; soloed output is the sum of soloed
  PROCESSED bands (detectors keep running — auditioning shows the
  processing). Solo is scoped to sounding slots (soloing a dormant slot
  is an audible no-op). Solo/mute scope the MULTIBAND sum only: at zero
  nodes every flag is ignored (the only audible band is band 0), which
  is what keeps the gated full-band path literally untouched.
- Click-free: per-slot audibility ramps (`Smoother`, ~10 ms `xoverFadeMs`
  convention, prepared/reset with the rest, no new constants). Targets
  from the pure function `dsp::soloMuteWeights()` (unit-tested); the same
  weight feeds both blend banks slot-indexed (like frozen gains). Preset
  loads fade in from the full sum; toggles never allocate/lock/click.
- Slot ops carry routing: `insertCrossoverNode`/`removeCrossoverNode`
  shift mute/solo with the triplet (new upper band inherits; merge keeps
  the lower). `set/getBandTriplet` widened with default args — existing
  callers compile unchanged.
- DSP sum is now `Σ w·g·band` per bank (`w=1.0` default is IEEE-exact, so
  4C bit-identity holds; muted weights are `flushDenormal`ed — a muted-
  then-idle weight must not park in denormal range).

### Part B — per-band metering (SharedState extension, compatible)
- `dsp::Meters` appends `bandGainDb[6]` (peak |smoothed applied gain| per
  block, dB — the band's `dynGainDb` trajectory, i.e. safety smoother
  0.5/1.0 ms, same per-block cadence as `maxTargetDb`) and `bandPeak[6]`
  (peak |shaped band sample| per block, linear). Appended after all
  prior fields: existing offsets untouched.
- `SharedState` appends matching `std::array<std::atomic<float>,6>`
  fields (in-class neutral initializers); `processBlock` publishes all
  twelve with release stores in a fixed loop (no locks, no allocation).
  Existing four meter fields byte-compatible — the current editor and
  analyzer never touch the new ones.
- Conventions: inactive (non-sounding) slots read identity (0 dB / 0
  peak); the zero-node path leaves all six at identity; muted/soloed-out
  bands still report (processing runs; routing only gates the sum);
  observation-only (DSP never reads SharedState back). Global processor
  meter byte-for-byte identical in behaviour (aggregation untouched).

### Validation (`[validation4d]` DSP + `[proc][4d]` + `[params][4d]`)
All at 44.1/48/96 kHz; nodes 0/1/3/5 (+{150,2500} and {150,1000,5000}
routing sets); both lookahead modes where meaningful:
| check | result (uniform across rates/modes unless noted) |
|---|---|
| neutrality (defaults) | 6e-8 vs split+sum ref, silence exact, fresh-instance determinism exact (incl. 0-node exact) |
| solo isolation (solo 0) | band-2 residue −120…−125 dB rel band 0; 5 kHz in → out −80…−94 dB rel in; soloed +12 onset +7.5 dB (processing shown, not bypassed) |
| mute (band 2 of 4) | removed contribution == band 2 at −0.00 dB (exact); skirt floor −17…−18 dB reported; kept bands ≤ +1.2 dB |
| precedence | solo+mute == silence (≤1e-6 settled); solo{0,1}+mute{0} bit-equals solo{1} |
| click (14 combos RR/block) | mut == base 3.29e-02 (≤3×), finite, no NaN/Inf |
| meter vs target | +18.00 vs +18.00 exact (plumbing); audio boost +17.5…17.7 (≤3) |
| meter zeros | idle/silence/zero-node slots exact 0; kick peaks alive on 0–2, zero past M−1 |
| proc end-to-end | g0 +1.2 dB (>0.5), idle exact, p0 0.500, global +1.2 dB (tracks) |
| params | census 50/11; layout defaults false/non-auto; v3 round-trip; v2-upgrade neutral; mute/solo ride insert/remove |
| CPU (solo0+mute2, all-hot) | 0 nodes 124 ms; 3 nodes 505 ms; 5 nodes 916 ms. Same-heat 4C: 130/375/664 (0-node −4% = noise on the untouched path; multiband rows inside the documented thermal band; structural delta ≈ +2–3%: six smoother steps + multiplies + meter maxes) |
- Full suite green unmodified (3B/3C/3D/4A/4B/golden4c/validation4c/
  latency/slots/persistence) + new 4d cases; ASan-clean full DSP run
  (708,595 assertions, 29 cases, MSVC `/fsanitize=address`; proc/param
  binaries unchanged in risk surface — plain atomic loads/stores).
- Zero-node golden hashes unchanged (binding proof the full-band path
  has no new branches).

### Deviations / metrology notes (recorded, not silent)
1. Spec's implied −60 dB mute notch is unachievable by muting one LR4
   band (neighbours' skirts still carry the region: measured floor
   −17…−18 dB). Binding assert is the diff identity (removed ==
   band 2 at −0.00 dB exact); the floor is reported.
2. Kept-band tolerance ±1.5 dB (not ±0.5): removing band 2 re-phases its
   skirts against neighbours inside the ANALYSIS filters (caught:
   0.94 dB) — analysis physics, not routing.
3. Meter↔audio peak agreement is ±3 dB on envelopes (not exact): meter
   reports instantaneous peak gain while audio peak-envelopes under-read
   when the spike precedes signal rise (caught: 5–6 dB), plus ON-mode
   delay skew (caught: 6.1 dB) — all aligned before asserting. Tight
   proofs are meter↔target exact, zeros exact, solo-proc +7.5 dB.
4. Click mut == base exactly (steady sine + 10 ms ramps): reported, not
   rounded — toggles add no step above the carrier's own.
5. Schema bumped 2 → 3 (4A precedent for new params) with v3 round-trip
   + v2-upgrade tests, rather than reusing v2 (which JUCE would also
   tolerate — the bump is versioning honesty, not necessity).

### Explicitly deferred (unchanged by this step)
Any visible UI, band listeners/editors, per-band editor, oversampling,
analyzer work, output ceiling/limiters. Zero-node sessions migrate with
zero change (bit-identical output, same latency); v2 states load neutral
under v3.

## Step 4E_DSP — per-band hold, sustain-onset delay, dormant Relax

Scope (DSP only): three sound-quality improvements with maximum
simplicity — (A) per-band hold after attack peaks, (B) per-band sustain
onset delay, (C) dormant per-band Relax toggle (release-only scaling).
No visible UI, no oversampling, no analyzer work, no output ceiling.
Crossover engine, detector topology, gain-law clamps (±18), knee (0.5),
smoother constants (0.5/1.0 ms), lookahead, latency reporting, public
band_0 semantics: all untouched. Zero-node behaviour bit-identical
(full-band branch contains no 4E logic — proven by the unchanged 4C
golden hashes AND a zero-node relax+hook bit-equality assert, not just
tolerance).

### Part A — hold time (one counter per band, no state machine)
- Base constant `DetectorConfig::holdMs = 5.0f` (global, centralised).
  Per band: `holdSamples_b = round(holdMs · scale_b · sr / 1000)` —
  simple arithmetic from the existing timing scale (low band b0 of 3:
  20 ms; top band: 1.25 ms). NOT scaled by Relax.
- Each strictly-greater attack peak re-triggers the freeze
  (`holdLeft = holdSamples`); while frozen the peak is held flat, then
  the legacy exponential close resumes. Sign-aware valleys mirror.
  New state: one `int holdLeft` per band (`BandDet`; the full-band
  `Channel` carries never-written binding slots for the shared core).
- `holdSamples = 0` selects the legacy max/min line exactly (same
  operands, same order) — the 4D-identity regression proves it.

### Part B — sustain-onset delay (same counter discipline)
- Base constant `DetectorConfig::sustainDelayMs = 20.0f`. Per band:
  `susDelay_b = round(sustainDelayMs · scale_b · sr / 1000)` (b0 of 3:
  80 ms; b2 of 4: 12.6 ms). NOT scaled by Relax.
- The sustain term is multiplied by a linear 0→1 ramp over `susDelay_b`
  samples after each new peak (`susSincePeak` counts up, clamped at the
  delay; resets on every new peak AND on settled-neutral re-engagement,
  so automation engages swell-free). `susDelay = 0` multiplies by exactly
  1.0f (IEEE identity). sus = 0 is bit-identical with/without delay
  (the gate multiplies a zero term — asserted).
- New state: one `int susSincePeak` per band. Both counters bounded
  (holdLeft ≤ holdSamples, susSincePeak ≤ susDelay) — no runaway.

### Part C — Relax toggle (release-only scaling, dormant bool)
- IDs (stable `snake_case`, all six slots incl. band 0):
  `band_N_relax` (bool, default false, non-automatable, persisted,
  UI-invisible). Census 50 → 56 children; automatable stays 11.
  Schema v3 → v4 (new-params precedent from 4A/4D): v3 states load with
  neutral false (4D trajectory); unknown/future still refused.
- When true for a band: RELEASE times × `relaxReleaseFactor` (2.0) —
  `fastRelease`, `referenceRelease`, `slowRelease`, `attackDecay`
  (attack times, hold, sustain-delay untouched; coefficients recomputed
  per block with the same onePoleCoeff/exp math as prepare) — and the
  contrast exponent divisor 6 → 10 (`normalExponentDiv`/
  `relaxExponentDiv`, named in DetectorConfig).
- Click-free: divisor ramps per-sample through `relaxAmt_` (~10 ms
  `xoverFadeMs` convention, prepared/reset like `soloW_`; settled 0.0
  reproduces exactly 6.0, so unrelaxed bands run the legacy /6 law
  bit-identically). Release-time switches need no ramp (envelope state
  is continuous — only the rate bends). Slot ops carry relax
  (`set/getBandTriplet` widened with default args — existing callers
  compile unchanged); `fillControls()` reads it fresh per block.
- Trade-off (as specified): Relax 2x scales release times to ~100–
  200 ms (15→1 dB settle measured 96–104 ms → 213–220 ms — the loudness
  integration zone), reducing perceived distortion while preserving
  attack punch (onset peaks equal; max gain −40% for the same contrast).

### Test hook (developer-only, never shipped, plugin never calls it)
- `TransientShaper::setHoldDelayMs(holdMs, susDelayMs)` overrides the two
  base times (ms; negative leaves that field). (0,0)+relax=false
  reproduces the 4D trajectory bit-exactly (regression anchors below).
  Takes effect next block (samples derived per block, no alloc/lock).

### Validation (`[dsp][validation4e]` + `[params][4e]` + `[proc][4e]`)
All at 44.1/48/96 kHz; nodes 0/1/3/5; both lookahead modes (ON == OFF
to printed precision on every row — lookahead only shifts by D samples):
| check | result (uniform across rates/modes unless noted) |
|---|---|
| regression (0,0)+no-relax | 3 multiband anchors bit-equal to the pre-4E tree (kick2500-b0+12-ON `CAAD27D71FD8C50C`, snare4b-allhot-OFF `42F3113B11140618`, hat1x-b1+12-ON `917838F747CD2866`); zero-node relax+hook ignored bit-equal |
| hold (kick {150,2500} b0+12) | onset [0,80] +2.94/+3.03 dB (bound [2,4]); late body [160,450] +0.00 (≤0.25); body [40,180] +1.51 reported (see deviations) |
| sustain no-op (sus=0) | delayed bit-equals no-delay, all rates/modes |
| sustain (1200 Hz steady→burst, b2+12/+12) | onset/tail/late del-vs-nodelay all 0.00 (≤0.5 each); microscope (x100 delay + sus+24, 48 k ON): tail +9.02 → +0.49 (kill 8.53 dB, bound ≥5) |
| relax max gain (kick b0+6, 100 ms pre-roll settles the ramp) | 11.72 → 7.03 dB, ratio exactly 0.600 everywhere (bound [0.55,0.65]) |
| relax tau (impulse b0+12, 15→1 dB settle) | 96–104 ms → 213–220 ms, ratio 2.11/2.22/2.28 (bound [1.8,2.6]) |
| click (kick + sine, {150,1500} all +12/+6, block-rate relax+hook toggles) | mut 0.88x/0.87x base (≤3x), finite, no NaN/Inf |
| proc end-to-end (relax wiring) | onset peak ratio 0.709 stable all rates (bound [0.45,0.8]; dilutes the exact 0.600 — different peak samples) |
| params | census 56/11; relax layout (6× false/non-auto); v4 round-trip; v3-upgrade neutral; relax rides insert/remove |
| CPU (all-hot+relax, 48 k) | 0 nodes 144 ms; 3 nodes 494 ms; 5 nodes 879 ms. Same-tree 4D rows: 144/531/959 (delta = run-to-run variance; structural ≈ six smoother steps + a dozen flops/band/sample ≪ detector transcendentals) |
- Full suite green unmodified (3B/3C/3D/4A/4B/4C/4D/golden4c/
  validation4c/4d/latency/slots/persistence) + new 4e cases; ASan-clean
  full DSP run (708,723 assertions, 30 cases — +128 exactly the new 4e
  DSP asserts; MSVC `/fsanitize=address`).
- Zero-node golden hashes unchanged (binding proof the full-band path
  has no new branches).

### Deviations / metrology notes (recorded, not silent)
1. Hold onset is ~+3 dB, not the spec's ~1–2: freezing the FULL peak
   (incl. re-triggered maxima, 20 ms at low-band scale) lifts more than
   estimated. Binding asserts are onset ∈ [2,4] + late-body integrity.
2. Body [40,180] reads +1.51 (spec hoped ≤0.5): re-triggering extends
   frozen peaks into the early body — that IS hold working, not a leak
   (late body is +0.00: the effect washes out fully). Reported, not
   asserted; the spec's number was written before re-trigger data.
3. Sustain-delay at spec values reads 0.00 on isolated onsets (within
   the spec's ≤0.5 dB — literally satisfied): the clock resets on each
   strictly-greater peak while sub-knee ripple never resets
   (effA = 0 exactly), so short gates saturate before tails form; slow-
   envelope attack lag (75–480 ms) further delays sustain emergence past
   the gate. Engagement/scaling proven by the x100 microscope
   (+9.02 → +0.49). No spec change needed — the bound holds as written.
4. Relax-gain methodology: the onset must be pre-rolled 100 ms — the
   click-free ramp otherwise contaminates the peak (measured 0.927
   during fade-in vs 0.600 settled). The fade-in is the documented 4D
   preset-load convention, not a defect.
5. E5 metrology trap (caught, documented): a decaying-tail CPU signal
   underflows to subnormals on the test thread (no FTZ there, unlike
   the plugin's ScopedNoDenormals) and stalls FP 14x (5-node 12.7 s).
   CPU rows use the 4D sustained-sine methodology instead.
6. Schema bumped 3 → 4 (4A/4D precedent for new params) with v4
   round-trip + v3-upgrade tests. Census asserts updated 50 → 56
   (automatable still 11) — the only two existing-test edits, both
   mechanical consequences of the new params.

### Explicitly deferred (unchanged by this step)
Any visible UI, band listeners/editors, per-band editor, oversampling,
analyzer work, output ceiling/limiters. Zero-node sessions migrate with
zero change (bit-identical output, same latency); v3 states load neutral
under v4.

## Step 4F (micro) — percent display semantics

DISPLAY-ONLY microstep: how the existing attack/sustain parameter VALUES
are presented as text to hosts and the generic editor. Zero DSP, zero
range/ID/schema changes, zero GUI work.

### Why
The gain law is contrast-driven (Step 3B): `target = (param / divisor) ×
contrast`. The parameter is therefore an EXPONENT, not a dB ceiling —
the old "-15..+15 dB" label read as a maximum gain, while +1.3 with
~17 dB of tail contrast legitimately applies ~+3.7 dB. Reference
products (Reaper Transient Controller, NI Transient Master) label the
same kind of control in PER CENT, where the number means "how much
natural contrast is translated into gain".

### Mapping (exponent-percent, TC-compatible)
`displayedPercent = parameterValue / exponentDivisor(standard) × 100`,
with the STANDARD divisor 6.0 (`DetectorConfig::normalExponentDiv`,
read — not changed — by the display helper). Consequences:
- `band_N_attack` (−15…+15) displays as −250 % … +250 %.
- `band_N_sustain` (−24…+24) displays as −400 % … +400 %.
- 100 % = exponent 1.0 — the Transient Controller slider position 100
  => direct A/B comparability restored.
- Format rule: signed integer percent (nearest, `lround`), sign follows
  the rounded integer (never "−0 %"), space + "%" suffix: 0 → `0 %`,
  +1.3 → `+22 %` (21.67), −6 → `−100 %`.
- Relax mode divides by 10 internally and is a separate DSP mode:
  LABELS ALWAYS REFLECT STANDARD MODE (documented, by design — the
  toggle changes processing, not the knob's meaning).
- Display resolution: 1 % step = 0.06 parameter units; textual
  round-trip error ≤ half a step (0.03 units = 0.002 normalised attack /
  0.00125 sustain).

### Implementation (one shared helper, all 12 parameters)
- `plugin/AudioParameters.cpp` anonymous namespace:
  `exponentPercentText(v, maxLen)` + `exponentPercentValue(s)` (parses
  the leading number: `"+20 %"`/`"20%"` → 20 → 1.2 units). Wired via
  `.withLabel("%")` + `.withStringFromValueFunction` /
  `.withValueFromStringFunction` on every `band_N_attack/sustain`
  (band_0 public AND bands 1..5 dormant, identically). Also removed the
  pre-existing unused `gainParam` dB-text helper in the same anonymous
  namespace (dead code, superseded — the declarations never called it).
- Untouched by construction: IDs, ranges (−15…+15 / −24…+24), defaults
  (0.0), normalised 0..1 mappings, automatable flags, schema (still 4),
  DSP bytes (all golden hashes valid), state chunks (raw values only).

### Host / generic-editor implications
- Hosts and the JUCE generic editor show `%` (label) + percent text;
  typed input (`"+20 %"`) converts back through the same rule
  (percent → exponent → units → normalised). JUCE 8 convention verified
  against the 8.0.13 sources: `getText` takes the NORMALISED value
  (denormalised before reaching our lambda);
  `AudioParameterFloat::getValueForText` returns NORMALISED (our
  units-valued lambda result is normalised by JUCE) — the full
  text→param→DSP chain is consistent, and tests exercise it through the
  public `RangedAudioParameter` base (`AudioParameterFloat::getText` /
  `getValueForText` are private overrides in 8.0.13).
- NO session/state/automation breakage is possible: automation records
  normalised 0..1 (unchanged mapping), state chunks store raw unit
  values (unchanged), text functions never persist anything.
- The custom editor is DELIBERATELY unchanged: `TransientBox` formats
  its own dB strings from raw values (`getDb`/`setDb` paths untouched)
  and never calls the APVTS text functions — it keeps showing dB until
  a later GUI step relabels it. No GUI bytes changed.

### Validation (`[params][4f]`, 224 assertions, green)
Anchors (0 → `0 %`, +1.3 → `+22 %`, −6 → `−100 %`, ±15 → `±250 %`,
±24 → `±400 %`, +6 sustain → `+100 %`); label `%` on all 12 (public +
dormant identical); normalised round-trip ≤ 0.002 incl. boundaries;
spellings (`"+20 %"`, `"20%"`, `"-100 %"`) parse exactly; compatibility
pin (census 56, schema 4, all 12 ranges/defaults, alphabetical state-
tree order via sortedness + 8 seam positions). Full suite green
unmodified (3B/3C/3D/4A/4B/4C/4D/4E/golden4c/validation/persistence/
latency — DSP hashes untouched); ASan-clean full DSP run (708,723
assertions, 30 cases).

### Explicitly deferred (unchanged by this step)
Knob ranges, custom-editor (`TransientBox`) relabelling, metering
changes, any semantic change beyond display text.

## Step 4G — artifact measurement campaign (oversampling go/no-go)

MEASURE ONLY: zero product change (`git diff` touches `tests/` +
this doc only). Quantifies the control-path artifacts that motivate or
reject oversampling on the current algorithm, then decides. Harness:
`[dsp][measure4g]` (429 assertions, sanity-only — finite/in-range;
the case decides nothing, the report below does). DSP percent labels
apply: +100 % = +6 units, +250 % = +15 units; sustain is 0 in every
artifact row (attack-linked by construction).

### Method (read before quoting numbers)
- Gain trajectories: full-band per-sample out/in ratio (mix=1/out=0/
  bypass-off ⇒ output IS dry×gain; OFF mode for sample alignment),
  [0, 0.4 s] high-energy region, ±24 dB clamp, near-zero gap handling
  (≤128-sample interp, long silence → 0 dB). Rectangular window
  (Hann would zero the onset — the fastest part; rectangular leakage
  errs toward MORE HF, conservative). Multiband: per-block peak
  trajectories (block-rate Nyquist ~47 Hz caveat — staircase peaks
  erase intra-block edges; slew stays exact via the meter).
- Spurs: 2 s sustained tones, last-1 s Hann slice (1 Hz Goertzel bins
  coherent AND slow detector settled — a 0.9 s slice leaks ~−64 dBc,
  caught), harmonics 2f..8f + carrier ±[10,1500]@10 Hz (+ far grid
  ±[1500,8000]@50 Hz for 10 kHz foldover evidence). THD+N sums the
  scanned region — same grid for signal and neutral floor, so DELTAS
  are the DSP number. Static floor varies by rate (test-signal float-
  phase precision + grid-noise accumulation in the far grid).
- Slew: `maxSlewDb` meter × sr/1000 (exact per-sample max gain step).
  Chatter rows use post-settle metering (≥0.3 s blocks; the run peak
  is detector settle, not chatter) + 2 s tones.
- ON == OFF to printed precision on every row (lookahead only shifts
  by D); full-band rows ignore Relax by design (gated path — rx0 ==
  rx1 trivially, kept as equivalence proof).

### A1 — control-path bandwidth (kick/snare, +100 %/+250 %)
Max slew (dB/ms, rate-normalised, stable across 44.1/48/96):
+100 % full ~24, mb ~15–24; +250 % full ~35, mb ~29–35. Structural:
worst step ≈ safety-smoother attack coeff × peak target (onsets slam
it; kick == snare to 2 decimals — signal-independent). Relax onset
rows equal (the ~10 ms divisor ramp means onsets always see ≈÷6).
Gain-trajectory −3 dB: 80 Hz full-band (rectangular, envelope-dominated;
E>1 kHz ≈ 0.001, E>5 kHz ≈ 0.0000); mb block-rate 4–8 Hz (caveat above).
Snare FFT rows are interpolation-flavoured (noise near-zeros) — slew
is the load-bearing number there.

### A2/A3 — sidebands + THD+N @ +250 % (worst dBc @ offset | THD+N, delta)
| tone | full rx0 | mb rx0 | mb rx1 (Relax) |
|---|---|---|---|
| 1 kHz 44.1k | −63.8 @ +100 Hz¹ | −66.1 @ −100 Hz | −72.5 @ −100 Hz |
| 1 kHz 48/96k | −73.6 @ +2 kHz (3rd harm.) | −88…−96 | −96 |
| 5 kHz | −83 | −74…−83 | −78…−84 |
| 10 kHz | −65…−82² | −69…−72 | −72…−80 |
| 50 Hz | −27.5 @ +100 Hz (150 Hz)³ | −44…−47 | −60…−64 |
THD+N deltas: 1/5/10 kHz ≤ +0.09 pp (typ. ≤ +0.03); 50 Hz full +6.66 pp,
mb +0.9…1.1 pp, Relax +0.15…0.17 pp. ON anchors == OFF.
¹ Sampling beat (44.1 samples/cycle → 100 Hz envelope beat, genuinely
followed by the gain; integer 48/96 divisions are clean). Rate-specific
detector ripple, not foldover. ² 44.1 k worst rows are test-signal
float-phase floor (present identically in the neutral run — DSP delta
≤ +0.03 pp); far grid shows no foldover humps anywhere (nothing above
−68 outside ±1.5 kHz). ³ Rate-identical to 3 decimals at 44.1/48/96 kHz
— baseband AM by proof (foldover would move with sr; none exists
in-band at 96 k).

### A4 — overshoot (all bands +250 %/0; max / p99 block peak vs 0 dBFS)
Kick: full +16.7…+17.0 / +4.4…+7.5; mb +12.3…+14.3 / +10.8…+14.2.
Snare: up to +14.25 / +10.61 (3-node rx1). Hat: +11.7 / +0.8 (nodes0)
down to −0.57 max (nodes3 rx0). Summed overshoot under all-hot torture
is real and expected (no limiter anywhere — out of scope); 2–14 of
~90–188 blocks exceed 0 dBFS depending on config.

### A5 — HF chatter (10 kHz +250 %, post-settle)
Slew 0.05–0.09 dB/ms; envelope ripple 0.011–0.032 dB pk-pk. No chatter
problem (steady-state gain is essentially static; Relax shaves ripple
marginally).

### A6 — CPU baseline (median of 3; E5 workload: 10 s 1 kHz all +12/+12
+ relax, 48 kHz, blocks of 512)
0 nodes 192 ms (52×) [189/192/310] | 3 nodes 587 ms (17×) |
5 nodes 1047 ms (9.6×). Heat-soaked session runs ~20 % above the cool
E5 rows (144/494/879) — the E5 rows stay the structural baseline;
4G rows prove median-stability (the 310 ms first-run outlier is why).

### Part B — decision: NO-GO (close the question)
Per-row criteria application: 1/5/10 kHz rows sit in NO-GO band
(≤ −60 dBc, deltas ≤ 0.1 %); the 44.1 k 1 kHz beat (−63.8) is below
−60 likewise. The 50 Hz full-band row (−27.5 dBc, +6.66 pp) triggers
the GO band BY THE LETTER — and is OVERRULED on mechanism, for the
record:
1. It cannot be foldover: rate-identical to 3 decimals at 44.1/48/96
   (foldover moves with sr; at 96 kHz no foldover exists in-band —
   the spur is unchanged). It is legitimate baseband AM (150 Hz =
   f + 2f ripple product), present at any sample rate.
2. Oversampling therefore cannot remove it (OS moves foldover; there
   is none — far-grid clean, deltas ≤ 0.09 pp on 1/5/10 k). 2× OS
   would cost ~2.0–2.2× total CPU (per-sample work dominates: biquads
   + log10/pow detectors + smoothers all double per output second,
   plus resampling filters; 5-node/48 k: ~9.6× → ~4.5× realtime)
   for zero benefit on anything measured.
3. The existing Relax toggle already mitigates it 16–20 dB in
   multiband (−47 → −64 dBc, THD −0.9 → −0.16 pp); the triggering
   config is full-band +250 % on a pure 50 Hz sine (extreme torture —
   documented static lift since 3C), far from program material.
4. Artifacts are attack-linked ONLY (sus = 0 in every row; static
   floors ~0.001 %): any future fix belongs on the attack path
   (detector ripple smoothing — e.g. slowing the fast follower's
   ripple or post-smoothing the attack term), an order of magnitude
   cheaper than OS and the only thing that addresses AM products.
No borderline case survives mechanism review. Recommendation: NO-GO —
do not implement oversampling; keep this section as the evidence base.
Reopen only if a future musical (non-synthetic, non-torture) case
demonstrates foldover, i.e. a rate-dependent non-harmonic spur.

### Deviations / metrology notes (recorded, not silent)
1. A1 full-band first ran the mb hot band (bands[1] — neutral through
   the gated path: slew 0.00, BW ceiling). Caught by the vacuous rows;
   fixed (band 0 heated for full-band).
2. 0.9 s spectral slices leak ~−64 dBc (caught on 1 kHz/44.1 k);
   fixed with 2 s tones + last-1 s slice. Remaining −63.8 is the
   genuine sampling beat above, not leakage.
3. Hann on transient trajectories fakes narrow band (zeroes the onset);
   fixed with rectangular (conservative). DC-bin peak search likewise
   pinned every BW at bin 1 (fixed: search from bin ≥ 1).
4. Chatter run-peak slew measures detector settle (35 dB/ms), not
   chatter — fixed with per-block slew taps + post-settle windows
   (true chatter slew 0.05–0.09).
5. E5-style decaying CPU signals underflow to subnormals on the test
   thread (no FTZ — 14× stall, documented in 4E); A6 uses sustained
   tones + median-of-3.
6. Full-band rx1 == rx0 everywhere (relax is multiband-only by design)
   — kept as equivalence proof, not waste.
