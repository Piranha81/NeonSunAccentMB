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
- IDs: stable `snake_case`, versioned `kSchemaVersion` (now 5). M1 covers `band_0_attack`,
  `band_0_sustain`, `band_0_enabled`, `mix`, `output`, `bypass`. Dormant multiband slots reuse
  `band_1..5_*` + `xover_0..4_enabled/hz` + `band_0..5_mute/solo` (4D) + `band_0..5_relax` (4E). Never rename.
- GUI reflects APVTS; no parallel state. Double-click `Attack/Sustain` → `0 dB` + `band_0_enabled=false` (meter frozen).
- State save/restore must version-gate; reject unknown/future schemas.

## 4. Build and distribution

- Use CMake 3.22+, C++20 and the debug/release presets or the native generator commands in [docs/BUILD.md](docs/BUILD.md).
- Preserve JUCE 8.0.13. Use SHA-256-verified upstream archives or documented local copies of pinned sources. Keep machine-specific paths in ignored local settings.
- Build VST3 and CLAP on Windows x64, VST3/AU/CLAP on macOS Universal (12.0+), and VST3/CLAP/LV2 on Linux x64 (Ubuntu 22.04 userspace, glibc 2.35, GCC 11).
- Standalone is disabled by default and exclusively for explicit local GUI work. It never ships or runs in CI.
- Preserve the names and existing wrapper/parameter identities. Use CLAP ID `com.neonsun.accent` and LV2 URI `urn:neonsun:plugin:accent`.
- Edit the authoritative `VERSION` via `python scripts/version.py`. Validate with CTest, pluginval at strictness 5, clap-validator, and LV2 discovery on Linux. Package validated native artifacts with the stable filenames and checksums in [docs/PACKAGING.md](docs/PACKAGING.md).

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

## 9. Authorization

Ask before Git state changes or remote Git/GitHub operations, including dependency acquisition via Git. Each operation requires separate approval. Inspect the working tree without optional locks. Preserve DSP, GUI, parameter semantics, and existing work. Consult the user on architecture, JUCE upgrades, licensing, compatibility baselines, visible IDs and material installer changes. Use English throughout.
