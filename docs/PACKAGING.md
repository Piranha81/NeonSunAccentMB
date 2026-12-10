# Packaging and distribution

Each platform can package as soon as its CTest suite and all required native plug-in checks pass. Its input is the build directory and the validator's record for the exact plug-in payloads. Use an unused output directory. The CI job named **Complete platform matrix** requires every platform's checks, packaging and artifact upload to succeed and serves as the gate for future public release work.

```sh
python scripts/package.py --build build/ci package \
  --validation build/ci/reports/validated.json --output build/ci/packages
```

- **Windows x64.** Inno Setup 6.3+ builds the EXE. CI pins the official 6.4.3 installer and checks its SHA-256. Set `ISCC_PATH` or use `--iscc` if it is outside normal discovery. Select VST3 or CLAP in the installer. Both use the matching formats under 64-bit Common Files. Inno tracks only installed files for uninstall. The build compiles a separate test installer with a temporary destination and exercises each component.
- **macOS Universal.** The ZIPs use ditto. The combined product PKG uses pkgbuild and productbuild. It installs under `/Library/Audio/Plug-Ins/{VST3,Components,CLAP}`. Package contents are tested by expansion without installing into the real plug-in directories.
- **Linux x64.** The individual and combined tarballs preserve executable modes. Extract the combined archive and run `./install.sh`. The default destinations are `~/.vst3`, `~/.clap` and `~/.lv2`. The optional `VST3_PATH_USER`, `CLAP_PATH_USER` and `LV2_PATH_USER` variables must be absolute paths. Use `--replace` for explicit replacement in unattended installs or `--no-replace` to fail on existing destinations. The default prompts before replacement and uses no sudo. The packaging test exercises installation and replacement in a temporary home.

The project owner confirmed successful manual installation of Accent on Windows 11 using the installer built before the state-loader correction. The corrected builds use the same installer implementation.

Each project emits eleven stable public filenames. For Accent the prefix is `NeonSunAccentMB`.

| Platform | Filename suffixes after the prefix |
| --- | --- |
| Windows | `-Windows-x64-Setup.exe`, `-Windows-x64-VST3.zip`, `-Windows-x64-CLAP.zip` |
| macOS | `-macOS-Universal.pkg`, `-macOS-Universal-VST3.zip`, `-macOS-Universal-AU.zip`, `-macOS-Universal-CLAP.zip` |
| Linux | `-Linux-x64-All.tar.gz`, `-Linux-x64-VST3.tar.gz`, `-Linux-x64-CLAP.tar.gz`, `-Linux-x64-LV2.tar.gz` |

The CI artifacts contain platform packages, a checksum file and a JSON distribution manifest. To collect the complete release, put the eleven package files from the same version in a new directory and pass the three original platform manifests. The collection gate checks each package's SHA-256, byte count and passed validation status.

```sh
python scripts/package.py --build build/ci manifest --output collected --require-all \
  --platform-manifest windows/distribution.json \
  --platform-manifest macos/distribution.json \
  --platform-manifest linux/distribution.json
```

`distribution.json` contains schemaVersion 1 and a packages array. Each entry supplies pluginId, productName, version, platform, architecture, format, packageType, filename, bytes, sha256 and validation. `validation` is `passed` when the packager produced these bytes from validated plug-ins, or `unverified` when files were collected or changed outside this call. `SHA256SUMS` uses standard sha256sum format. Re-run manifest generation after changing signed package bytes. Use CI stage logs and archived per-platform manifests to track provenance. A future download link can use `https://github.com/OWNER/REPOSITORY/releases/latest/download/FILENAME` regardless of source repository visibility.

## Future signing

The current packages are for development. Apple tools and JUCE may apply local ad-hoc signatures for loading. Future distribution requires a separate authorized signing and publishing workflow. Build and validate first, sign plug-in payloads in place and verify them, regenerate the validation record for the signed bytes, package, sign the installers, notarize and staple where applicable, verify the final packages, and regenerate both checksum and manifest. Keep any credentials outside untrusted PR jobs. Recheck that the release tag matches `VERSION` before publishing. Audit JUCE licensing and the notices in the final package.

See [Apple’s packaging guidance](https://developer.apple.com/documentation/xcode/packaging-mac-software-for-distribution) and [Inno Setup documentation](https://jrsoftware.org/ishelp/).
