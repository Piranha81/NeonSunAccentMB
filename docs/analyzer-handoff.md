# Spectrum analyzer — handoff
Dual-resolution display-only STFT. Audio thread: ring write + epoch bump.

## Files
`dsp/SpectrumMath.h` pure math (windows, tilt, ballistics, sub-bin interp).
`gui/SpectrumEngine.{h,cpp}` worker STFT + merge + ballistics + snapshots.
`gui/SpectrumAnalyzer.{h,cpp}` 30 Hz pull, log axis 20 Hz–20 kHz, paint.
`gui/SpectrumSettingsPanel.{h,cpp}` modal card, 5 APVTS-bound controls.
`plugin/AudioParameters.{h,cpp}` `spec_*` IDs (non-automatable, persisted).
`tools/spectrum_bench.cpp` CPU + acceptance tests (needs ACC_SPECTRUM_PERF).

## Threads / data flow
audio → SharedState ring → worker drains → LF (N, 75 %) + HF (1024, 75 %)
Hann FFTs → per-bin power density (dBFS/Hz) → crossover blend (400 Hz,
raised-cosine ±0.5 oct) → tilt once (1 kHz pivot) → ballistics (10 ms att /
speed rel) → optional fractional-octave smoothing → double-buffer swap.
UI timer pulls latest frame, per-pixel column-max stroke, skips empty bins.
Immutable Config + atomic front index; zero allocs/locks on audio thread.
Hidden editor: worker sleeps, timer watchdog only (zero analysis cost).

## APVTS IDs (`spec_*`, all non-automatable)
`spec_fft_size` 2048/4096/8192/16384 (def 8192) — LF path.
`spec_speed` 50–3000 ms log (def 300) — release/averaging time.
`spec_smooth` Off/1-12/1-6/1-3/1-1 oct (def 1/12 octave).
`spec_tilt_db` 0/3/4.5/6 dB/oct (def 4.5).
`spec_top` 0..-40 (def -20) + `spec_bottom` -60..-130 (def -100): paint window.
Fixed: Hann, 75 % overlap, 10 ms attack, HF 1024, Live, xover 400 Hz.
Old IDs removed (incl. `spec_range`); stale state falls back to defaults.
Reset button writes layout defaults via setValueNotifyingHost (no UndoManager).

## Known limitations
- Display unit is dBFS/Hz: sub-bin tones read low by 10·log10(binHz)
  (≈ −7.7 dB LF / −16.7 dB HF @48 kHz); continuum/tilt unaffected.
- Narrow Top/Bottom windows clip the curve at the plot edges (by design);
  same-side runs are omitted, never drawn along the edge.
- FFT-size switches shift pure-tone levels (density physics), not noise.
- Default CPU ≈ 2.2 % on the slow CI VM (FFT-bound, JUCE scalar FFT);
  ≈ 0.5–1 % projected on desktop hardware.

## Acceptance tests
`spectrum_bench [seconds]` (default 12): CPU default ≤1 % / max ≤2 %,
sine + 55 Hz density levels, sweep flat-run ≤3 bins, top-bin live/no-empty,
pink tilt-3 flat ±1 dB/oct + tilt-0 −3 dB/oct (30 Hz–16 kHz). Exit 0 = all pass.
`ctest` covers DSP math incl. sub-bin interpolation.
