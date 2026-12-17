# Accent — Multi-band Transient Shaper

Accent is a transient shaper by **NeonSun** with single-band processing and up to four active bands. See the [user manual](docs/MANUAL.md) for crossover editing and per-band controls.

## Build and distribution

Windows x64 and Linux x64 are stable distribution targets. All macOS Universal formats are experimental.
See [build and validation](docs/BUILD.md) and [packaging and distribution](docs/PACKAGING.md).
Configure from a supported native compiler shell. Build outputs are kept under the build directory.

## Architecture

- `dsp/` — pure C++20 static lib `accent_dsp` (zero JUCE). `TransientShaper` via `Controls`/`Meters`, `Smoother`, `SPSCRingBuffer`.
- `plugin/` — JUCE glue: `AudioProcessor`, `APVTS` (`AudioParameters.h`), `SharedState` atomics/FIFO.
- `gui/` — JUCE components + `AccentLookAndFeel`, `SpectrumAnalyzer` (lock-free FIFO, message-thread FFT).
- `tests/` — Catch2 tests for DSP, parameter layout and processor behavior.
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

Multiband processing uses the existing band and crossover parameter slots. Saved state uses the `PARAMETERS` root and `schema_version=5`.

## Processing

- Attack/Sustain at 0 dB → bit-transparent.
- Double-click Attack/Sustain resets to 0 dB and disables that box (`band_0_enabled=false`, meter frozen).
- `Mix` dry/wet + `Output` post-gain, both smoothed (30 ms). `Bypass` click-free via 8 ms ramp.
- Envelope: fast peak detector (1 ms attack / 40 ms release) + slow floor (120/300 ms) → transient weight `t = (peak−floor)/peak`.
- Denormals flushed per-sample.

## UI

The resizable editor shows the input spectrum, crossover nodes, per-band controls, and global Mix, Output and Bypass controls. Analyzer and lookahead settings are available from the footer.

## Assumptions

- No M/S or AAX. CLAP uses the existing DSP and parameter model.
- Spectrum is input-only (pre-DSP mono tap); dual-resolution STFT
  (LF 8k/16k + HF 512/1k/2k, 75% overlap default) runs on a dedicated worker
  thread, never on the audio thread. Settings live in non-automatable
  `spec_*` APVTS params, edited from the FooterBar cog modal panel.
- Analyzer costs nothing when hidden (worker sleeps, timer stopped).
- RT Avg mode = release floored at 500 ms; power-domain blend equals
  convert-then-blend mathematically with one log per bin per frame.

## License

NeonSun-owned source is licensed under the [MIT License](LICENSE). The plug-in is free for personal and commercial use. Bundled components have separate [license notices](THIRD_PARTY_NOTICES.txt).
