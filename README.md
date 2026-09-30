pr# Accent — Multi-band Transient Shaper (Milestone 1)

Premium multi-band transient shaper by **NeonSun**. Milestone 1 delivers a functional single-band core with a high-fidelity static UI canvas that will later support dynamic crossover management.

## Quick start

```sh
# JUCE 8.0.13 — either clone into ./JUCE or point JUCE_ROOT/JUCE_DIR
git clone --branch 8.0.13 https://github.com/juce-framework/JUCE.git JUCE

# Configure (VS 2026 on Win11; Ninja also works)
cmake --preset debug        # or release / standalone / vst3
cmake --build --preset debug
ctest --preset debug

# Standalone for UI iteration
cmake --build --preset standalone --config Release
./build/standalone/Accent_artefacts/Release/Standalone/Accent.exe
```

CI uses `base-ninja` (`Ninja Multi-Config`).

## Architecture

- `dsp/` — pure C++20 static lib `accent_dsp` (zero JUCE). `TransientShaper` via `Controls`/`Meters`, `Smoother`, `SPSCRingBuffer`.
- `plugin/` — JUCE glue: `AudioProcessor`, `APVTS` (`AudioParameters.h`), `SharedState` atomics/FIFO.
- `gui/` — JUCE components + `AccentLookAndFeel`, `SpectrumAnalyzer` (lock-free FIFO, message-thread FFT).
- `tests/` — Catch2 headless DSP tests.
- `cmake/` — JUCE/Catch2 helpers.

## Parameters (APVTS, stable `snake_case`)

| ID | Range | Default |
|---|---|---|
| `band_0_attack` | −15…+15 dB | 0 dB |
| `band_0_sustain` | −24…+24 dB | 0 dB |
| `band_0_enabled` | bool | true |
| `mix` | 0…100 % | 100 % |
| `output` | −24…+12 dB | 0 dB |
| `bypass` | bool | false |

Future bands reuse `band_1..5_*` (+ dormant `xover_0..4_enabled/hz` + `band_0..5_mute/solo`, 4D + `band_0..5_relax`, 4E). State save/restore is version-gated (`schema_version=4`).

## M1 behaviour

- Attack/Sustain at 0 dB → bit-transparent.
- Double-click Attack/Sustain resets to 0 dB and disables that box (`band_0_enabled=false`, meter frozen).
- `Mix` dry/wet + `Output` post-gain, both smoothed (30 ms). `Bypass` click-free via 8 ms ramp.
- Envelope: fast peak detector (1 ms attack / 40 ms release) + slow floor (120/300 ms) → transient weight `t = (peak−floor)/peak`.
- Denormals flushed per-sample.

## UI

800×600 min, resizable, dark FabFilter-inspired theme, header (`NeonSun / Accent / multi-band transient shaper`), central `A|S` boxes (drag vertical, hover brighten, vertical meter), footer (bypass/mix/output/settings stub), spectrum (input pre-DSP, Hann, 2048 FFT, log 20 Hz–Nyquist, 0…−100 dB), circled `+` on hover (visual only).

## Validation

```sh
# pluginval (strict)
pluginval --strictness-level 10 --validate build/vst3/Accent_artefacts/Release/VST3/Accent.vst3
```

## Assumptions

- M1 single-band only; `kMaxBands=6` reserves layout (crossover DSP ships headless since 4A — see `docs/multiband-handoff.md`).
- No M/S, no AAX/CLAP DSP.
- Spectrum is input-only (pre-DSP mono tap); dual-resolution STFT
  (LF 8k/16k + HF 512/1k/2k, 75% overlap default) runs on a dedicated worker
  thread, never on the audio thread. Settings live in non-automatable
  `spec_*` APVTS params, edited from the FooterBar cog modal panel.
- Analyzer costs nothing when hidden (worker sleeps, timer stopped).
- RT Avg mode = release floored at 500 ms; power-domain blend equals
  convert-then-blend mathematically with one log per bin per frame.

## License

Proprietary — NeonSun.
