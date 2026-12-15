# Building and validating

CMake 3.22+, C++20 and Python 3.11+ are required. The plug-in builds out of source with a single-config or multi-config generator. JUCE owns the VST3, AU and LV2 wrappers. free-audio provides the CLAP adapter. The logo is embedded in the binary through JUCE BinaryData.

| Platform | Architecture | Distribution targets |
| --- | --- | --- |
| Windows | x86_64 | VST3, CLAP |
| macOS 12.0+ | x86_64 and arm64 in each bundle | VST3, AU, CLAP |
| Linux | x86_64 | VST3, CLAP, LV2 |

## Dependencies

- JUCE 8.0.13 uses the platform-specific upstream source-containing release ZIP and its published SHA-256. A local copy can be supplied with `-DJUCE_ROOT=/path/to/JUCE` or the `JUCE_ROOT` environment variable. The local source must report exactly 8.0.13.
- Catch2 3.7.1 is test-only. CMake verifies the upstream tarball. For offline work supply `-DFETCHCONTENT_SOURCE_DIR_CATCH2=/path/to/Catch2`.
- CLAP uses three pinned upstream snapshots with SHA-256 digests in `cmake/NeonSunCLAP.cmake`. For offline builds, put the original archives named `<repository>-<revision>.tar.gz` in a shared directory and use `-DCLAP_ARCHIVE_DIR=/path/to/archives` so CMake verifies and extracts them. You can also supply a documented local checkout of the exact revisions via `-DCLAP_JUCE_ROOT=/path/to/clap-juce-extensions`, including both child directories.

| Repository | Upstream archive | Local path inside wrapper |
| --- | --- | --- |
| `clap-juce-extensions` | [Wrapper snapshot](https://codeload.github.com/free-audio/clap-juce-extensions/tar.gz/9fbefae3d9c3d130aafb558c1ec15427a4bd24be) | root |
| `clap` | [CLAP snapshot](https://codeload.github.com/free-audio/clap/tar.gz/29ffcc273be7c7c651f6c9953b99e69700e2387a) | `clap-libs/clap` |
| `clap-helpers` | [Helpers snapshot](https://codeload.github.com/free-audio/clap-helpers/tar.gz/a61bcdf0ecc2c8db1e80bfe8bf9cb7e8d9fd2bbc) | `clap-libs/clap-helpers` |

CMake never invokes Git to acquire these dependencies. Local source overrides are intended for known copies of the pinned versions. Put machine-specific settings in the ignored `CMakeUserPresets.json`. Use `-DNEONSUN_BUILD_CLAP=OFF` for a diagnostic build without that dependency and `-DBUILD_TESTING=OFF` to skip Catch2.

The VST3 SDK bundled in JUCE 8.0.13 is Steinberg SDK 3.8.0 (MIT). JUCE is licensed under the JUCE 8 EULA or AGPLv3. CLAP and its adapter/helpers use MIT. Catch2 uses BSL-1.0. The bundled Linux LV2 components carry their own permissive notices. Runtime validators are separate tools. Pluginval is GPLv3 and clap-validator is MIT. Their licenses do not change the project's source license. Review JUCE terms, bundled notices and other rights before distribution. See [JUCE 8 licensing](https://juce.com/legal/juce-8-licence/).

## Configure, build and test

Install the pinned test dependency into the Python interpreter CMake uses before running CTest.

```sh
python -m pip install --only-binary=:all: -r tests/requirements-dsp.txt
```

See [DSP regression criteria](DSP_REGRESSION.md) for the frozen reference and mandatory equivalence checks.

Windows with Visual Studio Build Tools and a Windows SDK:

```powershell
cmake -S . -B build/win -G "Visual Studio 17 2022" -A x64
cmake --build build/win --config Release --parallel 2
ctest --test-dir build/win -C Release --output-on-failure --timeout 120
cmake --build build/win --config Debug --parallel 2
ctest --test-dir build/win -C Debug --output-on-failure --timeout 120
```

For deployment, Windows Release binaries can require the Microsoft Visual C++ x64 Redistributable. Visual Studio 18 2026 also works. To use Ninja, load an x64 developer prompt first and use `cmake --preset release`, `cmake --build --preset release` and `ctest --preset release`. The `debug` presets use Debug. The `vst3` presets build only the VST3 wrapper. The `standalone` presets explicitly opt into the local GUI wrapper.

macOS with Xcode tools:

```sh
cmake -S . -B build/mac -G Ninja -DCMAKE_BUILD_TYPE=Release \
  '-DCMAKE_OSX_ARCHITECTURES=x86_64;arm64' -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0
cmake --build build/mac --parallel 2
ctest --test-dir build/mac --output-on-failure --timeout 120
```

Linux with Ubuntu 22.04 userspace, glibc 2.35 and GCC 11:

```sh
sudo apt-get install gcc-11 g++-11 ninja-build pkg-config lv2-dev lilv-utils xvfb xauth \
  libasound2-dev libfreetype6-dev libfontconfig1-dev libgl1-mesa-dev \
  libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev \
  libxrandr-dev libxrender-dev
CC=gcc-11 CXX=g++-11 cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux --parallel 2
xvfb-run -a ctest --test-dir build/linux --output-on-failure --timeout 120
```

Use a separate Debug build directory with a single-config generator. Keep the Ubuntu 22.04 userspace and GCC 11 even if the CI runner changes. An Ubuntu 22.04 x86_64 container on a supported Linux runner can supply that environment. GCC 11 links to the system libstdc++. Check `ldd` and ELF symbol versions before promising compatibility with an older runtime. WebKit, WebView2 and libcurl are disabled for the plug-ins.

The target build root contains `Accent_artefacts/<config>/` and `neonsun-<config>.json`. A build never installs into the system's plug-in folders.

## Version and validation

The DSP suite `accent_tests` has a 1,200-second CTest timeout for its measurement sweeps. The 120-second command-line timeout applies to the other test executables.

```sh
python scripts/version.py show
python scripts/version.py check-tag v0.0.0
python scripts/version.py set 0.1.0
python scripts/version.py bump patch
python scripts/version.py bump minor
python scripts/version.py bump major
```

Start at `0.0.0`. Set and bump commands report the old and new values and atomically replace only `VERSION`. Each stable SemVer component is limited to 0–255 for JUCE's numeric format fields. Set, bump and tag checks currently accept stable versions. A future prerelease feature needs tested mappings for each native metadata scheme. JUCE exposes `JucePlugin_VersionString` and `JucePlugin_VersionCode`. Semantic release versions are independent of APVTS state schema versions.

Use [pluginval v1.0.4](https://github.com/Tracktion/pluginval/releases/tag/v1.0.4) for VST3 and macOS AU at level 5. Pluginval's VST3 and AU suites exercise Steinberg validation and auval where available. Use [clap-validator 0.4.1](https://github.com/free-audio/clap-validator/releases/tag/0.4.1) for CLAP and Lilv `lv2info` to check LV2 bundle discovery. Run e.g.:

```powershell
python scripts/provision-validator.py pluginval --root C:/DevTools/Audio
python scripts/provision-validator.py clap-validator --root C:/DevTools/Audio
python scripts/validate.py --build build/win --config Release --logs build/win/reports
```

Set `PLUGINVAL_PATH` and `CLAP_VALIDATOR_PATH` to the reported executables, or use `--pluginval` and `--clap-validator`. Supply the official ZIPs via `--archive` when offline. The Windows pluginval checksum comes from the independently maintained Chocolatey recipe for the official asset. The macOS and Linux pluginval checksums were calculated from Tracktion's official assets. The CLAP validator ZIPs use upstream SHA-256 and contain an inner tarball on macOS and Linux. Validator binaries are excluded from release packages.

Processor state tests exercise the real JUCE processor through CTest. They cover valid round-trips and check that malformed or foreign state leaves parameter values, serialized state and subsequent audio output intact. Accent uses the `PARAMETERS` XML root and preserves supported schema versions.

The pinned JUCE–CLAP adapter can return success for a nonempty rejected state stream because JUCE's `setStateInformation()` returns no status. clap-validator reports this as `state-invalid-random`. The processor tests verify that rejected data leaves state intact. Pluginval level 5 remains the mandatory CI check. Level 10 is an additional Windows diagnostic.

Validation runs CTest for the selected configuration and checks the expected native formats, bundle structure, version metadata and architectures. The validation record is available after every required check passes. Logs include the CTest result and per-format reports. On Linux, Xvfb supplies a display when needed. On the disposable macOS CI runner only, validation registers a checked copy under the runner user's Components directory and removes it afterward. The runner always attempts `auval` for macOS packaging. The documented exit-code-2 component-not-found result for the expected AU identity is recorded as incomplete runtime validation. Only in that case, AU pluginval is recorded as unavailable and CLAP validation and experimental packaging can proceed. A discoverable AU must pass both auval and pluginval, and unexpected AU failures block packaging. Independent Mac testing is deferred. For LV2, a DAW smoke test can complement `LV2_PATH=<format-directory> lv2info urn:neonsun:plugin:accent`. If JUCE's built-in validator cannot run on a host, use Steinberg's standalone validator built from a matching SDK and log its result separately. Use the actual artifacts in an audio host to check bus support, editor behavior and restored parameters.

The CI workflow runs on pushes to the development and default branches, pull requests including drafts, and manual dispatch. Each platform compiles Release, runs CTest, validates native bundles, packages checked outputs and retains diagnostics. Review pull requests target `main`. Merging requires the complete native matrix to pass and separate approval. See [Packaging and distribution](PACKAGING.md).
