#!/usr/bin/env python3
"""Check native bundle metadata and run format-aware host validators."""

import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
from urllib.parse import unquote

from distribution import MATRIX, artifact, inventory, read_build, require_pe_x64, write_json


def logged(log, command, *, timeout=270, **kwargs):
    print(subprocess.list2cmdline([str(arg) for arg in command]), flush=True)
    with log.open("wb") as stream:
        completed = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT,
                                   timeout=timeout, **kwargs)
    if completed.returncode:
        print(log.read_text(encoding="utf-8", errors="replace"))
        completed.check_returncode()
    return log.read_text(encoding="utf-8", errors="replace")


def tool(option, variable, default):
    path = option or os.getenv(variable) or shutil.which(default)
    if not path:
        raise ValueError(f"Set {variable} to the pinned {default} executable")
    return str(Path(path).resolve())


def find_dumpbin():
    in_path = shutil.which("dumpbin")
    if in_path:
        return in_path
    tools_root = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer"
    vswhere = tools_root / "vswhere.exe"
    if not vswhere.is_file():
        return None
    installed = subprocess.check_output(
        [str(vswhere), "-latest", "-products", "*", "-requires",
         "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
        text=True, timeout=30).strip()
    if not installed:
        return None
    versions = sorted(Path(installed).glob("VC/Tools/MSVC/*/bin/Hostx64/x64/dumpbin.exe"),
                      key=lambda path: tuple(int(part) for part in path.parents[3].name.split(".")),
                      reverse=True)
    return str(versions[0]) if versions else None


def binary_for(bundle, fmt, system):
    if system == "macOS":
        contents = bundle / "Contents"
        with (contents / "Info.plist").open("rb") as stream:
            metadata = plistlib.load(stream)
        return contents / "MacOS" / metadata["CFBundleExecutable"], metadata
    if fmt == "CLAP":
        return bundle, {}
    if fmt == "VST3":
        location = "x86_64-win" if system == "Windows" else "x86_64-linux"
        filename = bundle.stem + (".vst3" if system == "Windows" else ".so")
        return bundle / "Contents" / location / filename, {}
    manifest = (bundle / "manifest.ttl").read_text(encoding="utf-8")
    references = set(re.findall(r"lv2:binary\s+<([^>]+)>", manifest))
    if len(references) != 1:
        raise ValueError(f"Expected one referenced LV2 binary in {bundle}")
    reference = unquote(references.pop())
    binary = bundle / reference
    if not binary.resolve().is_relative_to(bundle.resolve()):
        raise ValueError(f"Invalid LV2 binary reference: {reference}")
    for metadata in re.findall(r"rdfs:seeAlso\s+<([^>]+)>", manifest):
        path = bundle / unquote(metadata)
        if not path.resolve().is_relative_to(bundle.resolve()) or not path.is_file():
            raise ValueError(f"Invalid LV2 metadata reference: {metadata}")
    return binary, {}


def windows_version(binary):
    # Pass the path outside the command text so names with spaces remain literal.
    env = {**os.environ, "NEONSUN_VERSION_BINARY": str(binary)}
    script = ("$v=[Diagnostics.FileVersionInfo]::GetVersionInfo($env:NEONSUN_VERSION_BINARY); "
              'if (-not $v.FileVersion) { exit 1 }; '
              '"$($v.FileMajorPart).$($v.FileMinorPart).$($v.FileBuildPart)"')
    return subprocess.check_output(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script],
        env=env, text=True, timeout=30).strip()


def check_binary(binary, system, log, dumpbin):
    if not binary.is_file() or binary.stat().st_size == 0:
        raise ValueError(f"Missing or empty binary: {binary}")
    if system == "Windows":
        require_pe_x64(binary)
        if dumpbin:
            logged(log, [dumpbin, "/dependents", str(binary)])
    elif system == "Linux":
        with binary.open("rb") as stream:
            header = stream.read(20)
        if header[:6] != b"\x7fELF\x02\x01" or header[18:20] != b"\x3e\x00":
            raise ValueError(f"Expected an x86-64 ELF image: {binary}")
        dependencies = logged(log, ["ldd", str(binary)])
        if "not found" in dependencies:
            raise ValueError(f"Unresolved Linux dependencies in {binary}")
    else:
        slices = subprocess.check_output(["lipo", "-archs", str(binary)], text=True, timeout=30)
        if set(slices.split()) != {"x86_64", "arm64"}:
            raise ValueError(f"Expected both macOS slices: {binary}: {slices}")
        logged(log, ["otool", "-arch", "all", "-L", str(binary)])


def inspect_bundle(bundle, fmt, info, logs, dumpbin):
    system = info["platform"]
    binary, metadata = binary_for(bundle, fmt, system)
    check_binary(binary, system, logs / f"{fmt}-dependencies.txt", dumpbin)
    if system == "macOS":
        if any(metadata[key] != info["version"] for key in ("CFBundleShortVersionString", "CFBundleVersion")):
            raise ValueError(f"Incorrect macOS bundle version: {bundle}")
        if fmt in {"VST3", "AU", "CLAP"}:
            identity = info["id"] if fmt == "CLAP" else info["bundleId"]
            if metadata["CFBundleIdentifier"] != identity:
                raise ValueError(f"Incorrect bundle identifier: {bundle}")
        if fmt == "AU":
            components = metadata["AudioComponents"]
            major, minor, patch = (int(part) for part in info["version"].split("."))
            expected = {**info["au"], "version": (major << 16) | (minor << 8) | patch}
            if len(components) != 1 or any(components[0][key] != value for key, value in expected.items()):
                raise ValueError(f"Incorrect Audio Unit identity: {bundle}")
        extras = [path for path in (bundle / "Contents").rglob("*")
                  if path.is_file() and not path.is_symlink() and path != binary
                  and (path.suffix in {".dylib", ".so"} or any(
                      parent.stem == path.name and parent.suffix == ".framework"
                      for parent in path.parents))]
        for index, extra in enumerate(extras):
            check_binary(extra, system, logs / f"{fmt}-embedded-{index}.txt", dumpbin)
    if system == "Windows" and windows_version(binary) != info["version"]:
        raise ValueError(f"Incorrect Windows version resource: {binary}")
    if fmt == "VST3":
        manifest = bundle / "Contents" / "Resources" / "moduleinfo.json"
        # Steinberg's JSON representation allows trailing commas.
        text = manifest.read_text(encoding="utf-8")
        text = re.sub(r'("(?:\\.|[^"\\])*")|,(?=\s*[}\]])',
                      lambda match: match.group(1) or "", text)
        desc = json.loads(text)
        if desc["Name"] != info["product"] or desc["Version"] != info["version"]:
            raise ValueError(f"Incorrect VST3 name or version: {manifest}")
    if fmt == "LV2":
        manifest = (bundle / "manifest.ttl").read_text(encoding="utf-8")
        metadata = "\n".join(path.read_text(encoding="utf-8") for path in bundle.glob("*.ttl"))
        if f"<{info['lv2']}>" not in manifest or f'doap:revision "{info["version"]}"' not in metadata:
            raise ValueError(f"Incorrect LV2 metadata: {bundle}")


@contextmanager
def registered_au(bundle, enabled, logs):
    if not enabled:
        yield bundle
        return
    if os.getenv("GITHUB_ACTIONS") != "true" or os.getenv("RUNNER_OS") != "macOS":
        raise ValueError("Automatic AU registration is only available on the disposable macOS CI runner")
    directory = Path.home() / "Library/Audio/Plug-Ins/Components"
    directory.mkdir(parents=True, exist_ok=True)
    registered = directory / bundle.name
    # Exclusive creation prevents replacement of a previously installed unit.
    registered.mkdir()
    try:
        logged(logs / "AU-registration.txt",
               ["ditto", str(bundle), str(registered)])
        if inventory(registered) != inventory(bundle):
            raise ValueError("The registered AU differs from the built bundle")
        # Apple discovers AUv2 components in the per-user Components folder.
        # Ask the disposable user's registrar to restart if it is already running.
        subprocess.run(["killall", "AudioComponentRegistrar"], check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30)
        yield registered
    finally:
        shutil.rmtree(registered)


def validate_registered_au(au, logs):
    log = logs / "AU-auval.txt"
    command = ["auval", "-v", au["type"], au["subtype"], au["manufacturer"]]
    try:
        report = logged(log, command)
    except subprocess.CalledProcessError as error:
        lines = [text for line in log.read_text(encoding="utf-8", errors="replace").splitlines()
                 if (text := line.strip()) and text.strip("-")]
        identity = "VALIDATING AUDIO UNIT: " + " - ".join(f"'{value}'" for value in command[2:])
        expected = [
            "Specify -h (-help) for command options",
            identity,
            "ERROR: Cannot get Component's Name strings",
            "ERROR: Error from retrieving Component Version: -50",
            "* * FAIL",
            "TESTING OPEN TIMES:",
            "FATAL ERROR: didn't find the component",
        ]
        if (error.returncode != 2 or lines[:1] != ["AU Validation Tool"] or len(lines) < 3
                or not re.fullmatch(r"Version: [0-9.]+", lines[1])
                or not re.fullmatch(r"Copyright [0-9-]+, Apple Inc\. All Rights Reserved\.", lines[2])
                or lines[3:] != expected):
            raise
        print("Experimental macOS AU discovery failed before runtime testing. See AU-auval.txt.")
        return {"auval": "discovery-failed", "exitCode": 2, "pluginval": "not-run-discovery-failed"}
    if "AU VALIDATION SUCCEEDED" not in report:
        raise ValueError("auval did not report successful validation")
    return {"auval": "passed", "exitCode": 0, "pluginval": "passed"}


def validate(args):
    build = args.build.resolve()
    info = read_build(build, args.config)
    system = info["platform"]
    formats = MATRIX[system]
    au_runtime = None
    root = build / info["artifactRoot"]
    logs = args.logs.resolve()
    logs.mkdir(parents=True, exist_ok=True)
    record = logs / "validated.json"
    record.unlink(missing_ok=True)
    if system == "macOS" and not args.register_ci_au:
        raise ValueError("macOS packaging validation requires --register-ci-au on the disposable CI runner")
    expected = {fmt: artifact(root, info, fmt) for fmt in formats}
    suffixes = {".vst3", ".component", ".clap", ".lv2", ".aaxplugin", ".app"}
    found = {path for path in root.glob("*/*") if path.suffix in suffixes}
    if info.get("standalone") or (root / "Standalone").exists():
        raise ValueError("Use a clean distribution build with Standalone disabled")
    missing = set(expected.values()) - found
    extra = found - set(expected.values())
    if missing:
        raise ValueError(f"Missing plug-in outputs: {', '.join(path.name for path in sorted(missing))}")
    if extra:
        raise ValueError(f"Unexpected plug-in outputs: {', '.join(path.name for path in sorted(extra))}")
    payloads = {fmt: inventory(bundle) for fmt, bundle in expected.items()}

    pluginval = tool(args.pluginval, "PLUGINVAL_PATH", "pluginval")
    clap_validator = tool(args.clap_validator, "CLAP_VALIDATOR_PATH", "clap-validator")
    dumpbin = args.dumpbin
    if system == "Windows":
        dumpbin = dumpbin or find_dumpbin()
        if not dumpbin:
            raise ValueError("Provide Visual Studio dumpbin with --dumpbin")
    headless = ["xvfb-run", "-a"] if system == "Linux" and not os.getenv("DISPLAY") else []
    logged(logs / "CTest.txt", [
        *headless, "ctest", "--test-dir", str(build), "-C", args.config,
        "--output-on-failure", "--no-tests=error", "--timeout", "120",
    ], timeout=1560)
    for fmt, bundle in expected.items():
        inspect_bundle(bundle, fmt, info, logs, dumpbin)
        if fmt in {"VST3", "AU"}:
            register = fmt == "AU" and args.register_ci_au
            with registered_au(bundle, register, logs) as target:
                if register:
                    au_runtime = validate_registered_au(info["au"], logs)
                    if au_runtime["auval"] == "discovery-failed":
                        continue
                command = [pluginval, "--strictness-level", "5", "--timeout-ms", "120000",
                           "--validate", str(target)]
                logged(logs / f"{fmt}-pluginval.txt", [*headless, *command])
        elif fmt == "CLAP":
            binary, _ = binary_for(bundle, fmt, system)
            descriptor_tool = Path(__file__).with_name("clap-descriptor.py").resolve()
            report = logged(logs / "CLAP-descriptor.txt", [
                *headless, sys.executable, str(descriptor_tool), str(binary), str(bundle),
            ])
            descriptor = json.loads(report.splitlines()[-1])
            expected_descriptor = {"id": info["id"], "name": info["product"], "version": info["version"]}
            if descriptor != expected_descriptor:
                raise ValueError(f"Unexpected CLAP descriptor: {descriptor}")
            logged(logs / "CLAP-validator.txt", [
                *headless, clap_validator, "validate", "--jobs", "2", "--json", str(bundle),
            ])
        else:
            logged(logs / "LV2-discovery.txt", ["lv2info", info["lv2"]],
                   env={**os.environ, "LV2_PATH": str(bundle.parent)})
    if {fmt: inventory(bundle) for fmt, bundle in expected.items()} != payloads:
        raise ValueError("Plug-in payloads changed during validation")
    write_json(record, {
        "build": info,
        "ctest": "passed",
        "payloads": payloads,
        "status": "passed",
        **({"auRuntime": au_runtime} if system == "macOS" else {}),
    })


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", default="Release")
    parser.add_argument("--logs", required=True, type=Path)
    parser.add_argument("--pluginval")
    parser.add_argument("--clap-validator")
    parser.add_argument("--dumpbin")
    parser.add_argument("--register-ci-au", action="store_true")
    args = parser.parse_args()
    try:
        validate(args)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        parser.exit(1, f"validation: {error}\n")


if __name__ == "__main__":
    main()
