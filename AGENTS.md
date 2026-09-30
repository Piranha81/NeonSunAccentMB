# AGENTS.md — Accent: Multi-band Transient Shaper

> Rules for AI agents (and humans) working in this repo. Keep minimal, enforce relentlessly.

## 1. Architecture — no shortcuts

- **DSP** (`dsp/`): pure C++20, zero JUCE. Plain structs + raw buffers only. No `#include <juce*>`, no GUI headers, no file I/O in `process()`.
- **Plugin** (`plugin/`): JUCE glue (`AudioProcessor`, `APVTS`, state, buses). Calls DSP via `Controls`/`Meters` only. Never duplicate parameter state.
- **GUI** (`gui/`): depends only on `APVTS` + `SharedState` atomics/FIFO. Never touches DSP directly. All styling via `AccentLookAndFeel`.
- **Tests** (`tests/`): Catch2 headless. DSP testable without JUCE. `pluginval` for VST3.

**Forbidden in `processBlock` / `TransientShaper::process`:** allocation, mutex/lock, file I/O, logging, GUI calls, unbounded loops. Pre-allocate in `prepareToPlay`.

## 2. Real-time & threading

- `prepareToPlay` pre-allocates everything (channels, smoothers, ring buffers). `processBlock` never allocates.
- GUI↔DSP: atomics + `SPSCRingBuffer` (SPSC lock-free FIFO) only.
- Support variable `sampleRate` / `blockSize`. No fixed-size assumptions.
- Flush denormals (`ScopedNoDenormals` + `flushDenormal`).

## 3. Parameters — single source of truth

- All automatable params via `AudioProcessorValueTreeState`.
- IDs: stable `snake_case`, versioned `kSchemaVersion` (now 4). M1 covers `band_0_attack`,
  `band_0_sustain`, `band_0_enabled`, `mix`, `output`, `bypass`. Dormant multiband slots reuse
  `band_1..5_*` + `xover_0..4_enabled/hz` + `band_0..5_mute/solo` (4D) + `band_0..5_relax` (4E). Never rename.
- GUI reflects APVTS; no parallel state. Double-click `Attack/Sustain` → `0 dB` + `band_0_enabled=false` (meter frozen).
- State save/restore must version-gate; reject unknown/future schemas.

## 4. Build

- CMake single source, `CMakePresets.json`: `debug`, `release`, `standalone`, `vst3` (plus `base-ninja` for CI/Ninja M-C). VS generator is `Visual Studio 18 2026` on Win11 + Ninja Multi-Config.
- JUCE resolution: `$JUCE_ROOT` / `$JUCE_DIR` / `<root>/JUCE` / sibling `../*/JUCE` / `find_package`. Clone: `git clone --branch 8.0.13 https://github.com/juce-framework/JUCE.git JUCE`
- Targets: `accent_dsp` (static), `Accent` (VST3+Standalone, AU on macOS), `accent_tests` (Catch2). CLAP stub via `ACC_ENABLE_CLAP`, AAX disabled (`ENABLE_JUCE_AAX`).
- Enable `./build/<preset>/` locally; CI uses Ninja.

## 5. Code quality

- Idiomatic C++20 strict: `constexpr`, `noexcept`, `[[nodiscard]]` where appropriate, no legacy patterns.
- Compact, self-documenting; comments only for DSP maths/non-obvious.
- No dead code / `// TODO: implement`. Use `juce::` prefix where ambiguous.
- Warnings: `/W4 /permissive-` (MSVC) or `-Wextra -Wall -Wpedantic` (Clang/GCC). No warnings on `main`.

## 6. Workflow

- Verifiable milestones. Do not generate entire plugin in one pass.
- After each change: `cmake --build --preset <preset>` + `ctest --preset <preset>` must pass.
- If ambiguous, take simplest interpretation, document in `README.md#Assumptions`.
- Prefer `Ninja` for quick checks (`cmake -G "Ninja Multi-Config"`), VS for final.

## 7. Milestone 1 scope

- Single-band UI (band 0); crossover DSP ships headless (`kMaxBands=6`, up to 5 nodes, dormant APVTS). Crossover insertion UI is visual-only (circled `+` on hover). Current multiband state: see `docs/multiband-handoff.md` (latest Step section wins).
- No M/S, no AAX, no settings panel logic (stub), no multi-band DSP.
- Spectrum: pre-DSP input only, lock-free FIFO, message-thread FFT.

## 8. Definition of Done (M1)

- [ ] Compiles Win11 (VS2022/2026 BuildTools) + macOS, zero warnings.
- [ ] Standalone shows UI (800×600 min, resizable, header/central A-S/footer, spectrum, hover `+`).
- [ ] VST3 loads in `pluginval` (strict).
- [ ] `accent_tests` green (neutral transparency, bypass, envelope).
- [ ] Drag/double-click/mix/output/bypass click-free via smoothing.
- [ ] RT-safety: no alloc/lock on audio thread (checked via address sanitizer if available).
