#!/usr/bin/env python3
"""Package validated native plug-ins and generate distribution metadata."""

import argparse
import json
import os
import plistlib
from pathlib import Path
import shutil
import subprocess
import tempfile

from distribution import (DIRECTORIES, MATRIX, ROOT, artifact, inventory, read_build,
                          run, sha256, write_json)
from version import read_version


def package_names(prefix, system):
    architecture = "Universal" if system == "macOS" else "x64"
    stem = f"{prefix}-{system}-{architecture}"
    extension = "tar.gz" if system == "Linux" else "zip"
    entries = [(fmt, "archive", f"{stem}-{fmt}.{extension}") for fmt in MATRIX[system]]
    combined = {"Windows": "-Setup.exe", "macOS": ".pkg", "Linux": "-All.tar.gz"}[system]
    entries.append(("all", "archive" if system == "Linux" else "installer", stem + combined))
    return entries


def archive(output, stage, names, system):
    if system == "macOS":
        if len(names) != 1:
            raise ValueError("macOS ZIP expects one staging directory")
        run("ditto", "-c", "-k", "--sequesterRsrc", str(stage / names[0]), str(output))
    else:
        flags = "-a" if system == "Windows" else "-z"
        run("tar", flags, "-cf", str(output), "-C", str(stage), *names)
    with tempfile.TemporaryDirectory(dir=stage.parent) as temp:
        extracted = Path(temp)
        if system == "macOS":
            run("ditto", "-x", "-k", str(output), str(extracted))
            source = stage / names[0]
            names = [entry.name for entry in source.iterdir()]
        else:
            run("tar", "-xf", str(output), "-C", temp)
            source = stage
        if {entry.name for entry in extracted.iterdir()} != set(names):
            raise ValueError(f"Unexpected contents in {output.name}")
        for name in names:
            if inventory(source / name) != inventory(extracted / name):
                raise ValueError(f"Payload changed in {output.name}: {name}")


def copy_payload(source, destination, system):
    if system == "macOS":
        run("ditto", str(source), str(destination))
    elif source.is_dir():
        shutil.copytree(source, destination, symlinks=True)
    else:
        shutil.copy2(source, destination, follow_symlinks=False)


def build_windows_setup(output, work, source_root, info, documents, iscc):
    license_file, notice = documents
    compiler = iscc or os.getenv("ISCC_PATH") or shutil.which("ISCC.exe")
    if not compiler:
        base = Path(os.environ["ProgramFiles(x86)"])
        compiler = next(iter(base.glob("Inno Setup*/ISCC.exe")), None)
    if not compiler:
        raise ValueError("Set ISCC_PATH to the Inno Setup compiler")
    arguments = [
        f"/DArtifactRoot={source_root}", f"/DProjectLicense={license_file}", f"/DNoticeFile={notice}",
        f"/DPluginId={info['id']}", f"/DProductName={info['product']}",
        f"/DPackagePrefix={info['prefix']}", f"/DPluginVersion={info['version']}",
        str(ROOT / "packaging/windows.iss"),
    ]
    run(compiler, f"/O{output.parent}", *arguments)
    # The test build redirects both formats into the temporary test directory
    # and disables the normal registration and elevation behaviors.
    run(compiler, f"/O{work}", "/DTestLayout=1", *arguments)
    test_setup = work / output.name
    base = work / "test layout"
    for fmt in MATRIX["Windows"]:
        current = base / fmt
        run(str(test_setup), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART",
            f"/DIR={current}", "/TYPE=custom", f"/COMPONENTS={fmt.lower()}", f"/LOG={work / (fmt + '.log')}")
        installed = current / fmt / artifact(source_root, info, fmt).name
        if inventory(installed) != inventory(artifact(source_root, info, fmt)):
            raise ValueError(f"Installer payload changed: {installed}")
        verify_documents(current, documents)
        other = next(key for key in MATRIX["Windows"] if key != fmt)
        if (current / other).exists():
            raise ValueError(f"Installer also wrote the unselected {other}")


def verify_documents(directory, documents):
    for document in documents:
        installed = directory / document.name
        if not installed.is_file() or sha256(installed) != sha256(document):
            raise ValueError(f"Missing or changed license document: {installed}")


def build_macos_pkg(output, work, inputs, system, info, documents):
    components = []
    for fmt, source in inputs.items():
        root = work / fmt
        destination = root / source.name
        copy_payload(source, destination, system)
        package = work / f"{fmt}.pkg"
        component = work / f"{fmt}.plist"
        run("pkgbuild", "--analyze", "--root", str(root), str(component))
        with component.open("rb") as stream:
            properties = plistlib.load(stream)
        for bundle in properties:
            bundle["BundleIsRelocatable"] = False
        with component.open("wb") as stream:
            plistlib.dump(properties, stream)
        run("pkgbuild", "--root", str(root), "--component-plist", str(component),
            "--install-location", f"/Library/Audio/Plug-Ins/{DIRECTORIES[fmt]}",
            "--identifier", f"{info['id']}.pkg.{fmt.lower()}",
            "--version", info["version"], str(package))
        components.extend(("--package", str(package)))
    notice_root = work / "notices"
    notice_root.mkdir()
    for document in documents:
        shutil.copy2(document, notice_root / document.name)
    notices_package = work / "Notices.pkg"
    run("pkgbuild", "--root", str(notice_root),
        "--install-location", f"/Library/Application Support/NeonSun/{info['prefix']}",
        "--identifier", f"{info['id']}.pkg.notices", "--version", info["version"],
        str(notices_package))
    components.extend(("--package", str(notices_package)))
    run("productbuild", *components, "--identifier", f"{info['id']}.pkg",
        "--version", info["version"], str(output))
    expanded = work / "expanded"
    run("pkgutil", "--expand-full", str(output), str(expanded))
    verify_documents(expanded / notices_package.name / "Payload", documents)
    for fmt, source in inputs.items():
        matches = list(expanded.rglob(source.name))
        if len(matches) != 1 or inventory(matches[0]) != inventory(source):
            raise ValueError(f"Unexpected PKG payload for {fmt}")


def verified_entry(entry, au_runtime):
    if entry["platform"] != "macOS":
        return entry if au_runtime is None else None
    if au_runtime == {"auval": "passed", "exitCode": 0, "pluginval": "passed"}:
        return {**entry, "auRuntime": au_runtime}
    if au_runtime == {"auval": "discovery-failed", "exitCode": 2, "pluginval": "not-run-discovery-failed"}:
        status = "incomplete-au-runtime" if entry["format"] in {"AU", "all"} else "passed"
        return {**entry, "auRuntime": au_runtime, "validation": status}
    return None


def manifest(info, directory, require_all=False, validation_record=None, platform_manifests=()):
    version = read_version()
    if info["version"] != version:
        raise ValueError("Manifest build version differs from VERSION")
    manifest_file = directory / "distribution.json"
    previous = {}
    sources = ([manifest_file] if manifest_file.exists() else []) + list(platform_manifests)
    for source in sources:
        report = json.loads(source.read_text(encoding="utf-8"))
        if report["schemaVersion"] != 1:
            raise ValueError(f"Unsupported manifest schema: {source}")
        if any(entry["version"] != version or entry["pluginId"] != info["id"]
               for entry in report["packages"]):
            raise ValueError("Existing manifest belongs to a different plug-in or version")
        for entry in report["packages"]:
            if entry["platform"] != "macOS" and "support" not in entry:
                entry = {**entry, "support": "stable"}
            previous.setdefault(entry["filename"], []).append(entry)
    packages = []
    for system in MATRIX:
        for fmt, kind, name in package_names(info["prefix"], system):
            path = directory / name
            if not path.is_file() or path.is_symlink():
                if require_all:
                    raise ValueError(f"Missing package: {name}")
                continue
            size = path.stat().st_size
            if not size:
                raise ValueError(f"Empty package: {name}")
            digest = sha256(path)
            entry = {
                "pluginId": info["id"], "productName": info["product"], "version": version,
                "platform": system, "architecture": "universal-x86_64-arm64" if system == "macOS" else "x86_64",
                "support": "experimental" if system == "macOS" else "stable",
                "format": fmt, "packageType": kind, "filename": name,
                "bytes": size, "sha256": digest, "validation": "passed",
            }
            if validation_record is not None and system == info["platform"]:
                verified = verified_entry(entry, validation_record.get("auRuntime"))
            else:
                verified = next((candidate for candidate in previous.get(name, [])
                                 if candidate == verified_entry(entry, candidate.get("auRuntime"))), None)
            if verified is None:
                if require_all or validation_record is not None:
                    raise ValueError(f"No matching validated platform manifest entry: {name}")
                entry["validation"] = "unverified"
            else:
                entry = verified
            packages.append(entry)
    if not packages:
        raise ValueError("No matching packages found")
    write_json(manifest_file, {"schemaVersion": 1, "packages": packages})
    (directory / "SHA256SUMS").write_text(
        "".join(f"{item['sha256']}  {item['filename']}\n" for item in packages),
        encoding="ascii", newline="\n")


def package(args, info):
    system = info["platform"]
    source_root = args.build / info["artifactRoot"]
    inputs = {fmt: artifact(source_root, info, fmt) for fmt in MATRIX[system]}
    record = json.loads(args.validation.read_text(encoding="utf-8"))
    expected = {fmt: inventory(source) for fmt, source in inputs.items()}
    if (record.get("ctest") != "passed" or record["status"] != "passed"
            or record["build"] != info or record["payloads"] != expected):
        raise ValueError("Validation record does not match these exact plug-in artifacts")
    if verified_entry({"platform": system, "format": "AU"}, record.get("auRuntime")) is None:
        raise ValueError("Invalid AU runtime result for this platform")
    documents = [ROOT / "LICENSE", ROOT / "THIRD_PARTY_NOTICES.txt"]
    if any(not path.is_file() or not path.stat().st_size for path in documents):
        raise ValueError("Missing or empty distribution license document")
    document_names = [path.name for path in documents]
    output = args.output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    if output.exists():
        raise ValueError(f"Use a new output directory: {output}")

    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        work = Path(temp)
        result = work / "packages"
        result.mkdir()
        payload_root = work / "validated-payload"
        staged = {}
        for fmt, source in inputs.items():
            destination = artifact(payload_root, info, fmt)
            destination.parent.mkdir(parents=True)
            copy_payload(source, destination, system)
            if inventory(destination) != expected[fmt]:
                raise ValueError(f"{fmt} changed while copying the validated payload")
            staged[fmt] = destination
        inputs = staged
        for fmt, _, name in package_names(info["prefix"], system):
            destination = result / name
            stage = work / fmt
            stage.mkdir()
            if fmt != "all":
                bundle = inputs[fmt]
                copy_payload(bundle, stage / bundle.name, system)
                for document in documents:
                    shutil.copy2(document, stage / document.name)
                names = [stage.name] if system == "macOS" else [bundle.name, *document_names]
                archive(destination, work if system == "macOS" else stage, names, system)
            elif system == "Windows":
                build_windows_setup(destination, stage, payload_root, info, documents, args.iscc)
            elif system == "macOS":
                build_macos_pkg(destination, stage, inputs, system, info, documents)
            else:
                for key, bundle in inputs.items():
                    (stage / key).mkdir()
                    copy_payload(bundle, stage / key / bundle.name, system)
                for document in documents:
                    shutil.copy2(document, stage / document.name)
                install = stage / "install.sh"
                template = (ROOT / "packaging/install.sh").read_text(encoding="utf-8")
                script = template.replace("@PRODUCT_NAME@", info["product"])
                script = script.replace("@PACKAGE_PREFIX@", info["prefix"])
                install.write_text(script, encoding="utf-8", newline="\n")
                install.chmod(0o755)
                archive(destination, stage, [*inputs, *document_names, install.name], system)
                test_home = work / "temporary home"
                env = {**os.environ, "HOME": str(test_home)}
                for key in ("VST3_PATH_USER", "CLAP_PATH_USER", "LV2_PATH_USER"):
                    env.pop(key, None)
                run("sh", str(install), "--no-replace", env=env)
                for key, bundle in inputs.items():
                    installed = test_home / f".{key.lower()}" / bundle.name
                    if inventory(installed) != inventory(bundle):
                        raise ValueError(f"Installer payload changed: {installed}")
                installed_documents = test_home / ".local/share/NeonSun" / info["prefix"]
                verify_documents(installed_documents, documents)
                run("sh", str(install), "--replace", env=env)
                verify_documents(installed_documents, documents)
            if not destination.is_file() or not destination.stat().st_size:
                raise ValueError(f"Missing output package: {destination.name}")
        manifest(info, result, validation_record=record)
        result.rename(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", default="Release")
    commands = parser.add_subparsers(dest="command", required=True)
    make = commands.add_parser("package")
    make.add_argument("--validation", required=True, type=Path)
    make.add_argument("--output", required=True, type=Path)
    make.add_argument("--iscc")
    regenerate = commands.add_parser("manifest")
    regenerate.add_argument("--output", required=True, type=Path)
    regenerate.add_argument("--require-all", action="store_true")
    regenerate.add_argument("--platform-manifest", action="append", type=Path, default=[])
    args = parser.parse_args()
    try:
        info = read_build(args.build, args.config)
        if args.command == "package":
            package(args, info)
        else:
            manifest(info, args.output, args.require_all, platform_manifests=args.platform_manifest)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        parser.exit(1, f"distribution: {error}\n")


if __name__ == "__main__":
    main()
