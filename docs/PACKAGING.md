# Packaging and distribution

Windows x64 and Linux x64 are stable distribution targets. macOS Universal VST3, AU, CLAP and the combined PKG are experimental. The **Complete platform matrix** requires all three platform jobs, all eleven packages per product, and artifact upload. Every job must pass its build, CTest, architecture, applicable validators and package integrity checks. Only the documented macOS AU discovery failure is non-blocking. Use the validator's record for the exact plug-in payloads and an unused package output directory.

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

The CI artifacts contain platform packages, a checksum file and a JSON distribution manifest. To collect the complete release, put the eleven package files from the same version in a new directory and pass the three original platform manifests. The collection gate checks each package's SHA-256, byte count, support classification and allowed validation result.

```sh
python scripts/package.py --build build/ci manifest --output collected --require-all \
  --platform-manifest windows/distribution.json \
  --platform-manifest macos/distribution.json \
  --platform-manifest linux/distribution.json
```

`distribution.json` uses schema version 1. Each package entry records its identity, version, architecture, SHA-256, byte count, validation result and `support` (`stable` or `experimental`). Each macOS entry also records the actual `auRuntime` result, including the `auval` exit code and whether AU pluginval ran. If the confirmed discovery failure prevented AU runtime validation, the AU ZIP and combined PKG have `validation: incomplete-au-runtime`. The VST3 and CLAP ZIPs still require their own successful validators. A package without a matching trusted result is `unverified` and cannot satisfy `--require-all`. `SHA256SUMS` uses standard sha256sum format. Re-run manifest generation after changing signed package bytes.

## Draft releases

A pushed `vMAJOR.MINOR.PATCH` tag must match `VERSION`. After the complete native matrix passes, the workflow checks all eleven packages and creates a new GitHub Draft Release with the manifest, checksums and release notes. An existing release for the tag requires manual review. Publication is manual.

Use **Run workflow** for a dry run. It produces the same release set as a workflow artifact with a read-only repository token. Use **Re-run all jobs** if retrying release assembly, which uses artifacts from the same attempt.

Windows and Linux packages are unsigned. The macOS manifest records actual slice signatures and AU validation. macOS remains experimental and unnotarized. Prefer individual ZIPs for testing.

Future distribution signing should finalize the plug-in binaries before the validation inventory is captured. Verify the signed installers and any notarization tickets before collecting final hashes. Keep release credentials outside pull request and dry-run jobs. [Apple distribution guidance](https://developer.apple.com/documentation/xcode/packaging-mac-software-for-distribution) · [Microsoft SignTool guidance](https://learn.microsoft.com/en-us/windows/win32/seccrypto/using-signtool-to-sign-a-file).
