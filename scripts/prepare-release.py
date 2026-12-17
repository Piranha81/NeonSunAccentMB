#!/usr/bin/env python3
"""Collect the exact native packages for a GitHub release or a read-only preview."""

import argparse
import json
from pathlib import Path
import re
import shutil
import struct
import tempfile
import zipfile
import zlib

from distribution import MATRIX, sha256, write_json
from package import manifest, package_names
from version import read_version


PLATFORM_DIRS = {"Windows": "Windows-x64", "macOS": "macOS-Universal", "Linux": "Linux-x64"}
METADATA = {"distribution.json", "SHA256SUMS"}
MAC_ARCHES = {0x01000007: "x86_64", 0x0100000C: "arm64"}


def require_unsigned_pe(data):
    pe, = struct.unpack_from("<I", data, 0x3C)
    if data[:2] != b"MZ" or data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("Expected a Windows PE binary")
    optional = pe + 24
    magic, = struct.unpack_from("<H", data, optional)
    directory = {0x10B: 96, 0x20B: 112}.get(magic)
    if directory is None or any(struct.unpack_from("<II", data, optional + directory + 32)):
        raise ValueError("Unexpected Windows signing format or certificate table")


def mac_slice_signing(binary):
    magic, _, _, _, count, _ = struct.unpack_from("<6I", binary)
    if magic != 0xFEEDFACF:
        raise ValueError("Expected a 64-bit Mach-O slice")
    offset = 32
    for _ in range(count):
        command, length = struct.unpack_from("<II", binary, offset)
        if length < 8 or offset + length > len(binary):
            raise ValueError("Invalid Mach-O load command")
        if command == 0x1D:
            start, size = struct.unpack_from("<II", binary, offset + 8)
            signature = binary[start:start + size]
            magic, _, entries = struct.unpack_from(">III", signature)
            if magic != 0xFADE0CC0:
                raise ValueError("Unexpected Mach-O signature format")
            for index in range(entries):
                slot, start = struct.unpack_from(">II", signature, 12 + index * 8)
                if slot == 0:
                    directory, _, _, flags = struct.unpack_from(">4I", signature, start)
                    if directory == 0xFADE0C02 and flags & 0x2:
                        return "ad-hoc"
                    raise ValueError("Non-ad-hoc signing requires a separate distribution policy")
            raise ValueError("Mach-O signature has no CodeDirectory")
        offset += length
    return "unsigned"


def mac_signing(binary):
    magic, count = struct.unpack_from(">II", binary)
    if magic not in {0xCAFEBABE, 0xCAFEBABF} or count != 2:
        raise ValueError("Expected both Universal Mach-O slices")
    record = ">IIQQII" if magic == 0xCAFEBABF else ">5I"
    slices = {}
    for index in range(count):
        cpu, _, offset, size, *_ = struct.unpack_from(record, binary, 8 + index * struct.calcsize(record))
        if cpu not in MAC_ARCHES or binary[offset + 4:offset + 8] != struct.pack("<I", cpu):
            raise ValueError("Unexpected Universal slice architecture")
        slices[MAC_ARCHES[cpu]] = mac_slice_signing(binary[offset:offset + size])
    if set(slices) != set(MAC_ARCHES.values()):
        raise ValueError("Missing Universal slice")
    return slices


def signing_status(path, platform, fmt, product):
    if platform == "Linux":
        return {"container": "unsigned", "payload": "unsigned"}
    if fmt == "all":
        data = path.read_bytes()
        if platform == "Windows":
            require_unsigned_pe(data)
        else:
            magic, header_size, _, toc_size = struct.unpack_from(">4sHHQ", data)
            if magic != b"xar!" or not 0 < toc_size < len(data) - header_size:
                raise ValueError("Invalid XAR installer")
            toc = zlib.decompress(data[header_size:header_size + toc_size])
            if re.search(rb"<(?:[\w-]+:)?(?:x-signature|signature)\b", toc):
                raise ValueError("Signed macOS packages require a separate distribution policy")
        return {"container": "unsigned"}
    with zipfile.ZipFile(path) as archive:
        if platform == "Windows":
            binary = (f"{product}.vst3/Contents/x86_64-win/{product}.vst3"
                      if fmt == "VST3" else f"{product}.clap")
            require_unsigned_pe(archive.read(binary))
            return {"container": "unsigned", "payload": "unsigned"}
        extension = {"VST3": "vst3", "AU": "component", "CLAP": "clap"}[fmt]
        binary = archive.read(f"{product}.{extension}/Contents/MacOS/{product}")
    return {"container": "unsigned", "slices": mac_signing(binary), "notarized": False}


def release_notes(info, tag, report):
    mac = next(entry for entry in report["packages"] if entry["platform"] == "macOS")
    au = mac["auRuntime"]
    lines = [
        f"# {info['product']} {tag}",
        "",
        f"Built from revision `{report['sourceRevision']}` after the complete native matrix passed.",
        "",
        "- Windows x64 is stable. Setup and plug-in binaries are unsigned. Windows can warn or block installation and loading.",
        "- Linux x64 is stable. Use the existing unsigned format archives or user-local combined installer.",
        "- macOS Universal is experimental and unnotarized. Prefer individual ZIPs for testing. Gatekeeper and host rules can restrict loading.",
        f"- macOS AU validation reported `{au['auval']}` (auval exit {au['exitCode']}, pluginval `{au['pluginval']}`).",
        "",
        "See `distribution.json` for per-package signing status and verify downloads against `SHA256SUMS`.",
    ]
    return "\n".join(lines) + "\n"


def prepare(source, output, info, tag, revision):
    if tag != f"v{info['version']}":
        raise ValueError("Release tag must match VERSION")
    if not re.fullmatch(r"[a-f0-9]{40}", revision):
        raise ValueError("Expected a full source commit SHA")
    if output.exists():
        raise ValueError(f"Output already exists: {output}")

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        staging = Path(temp) / "assets"
        staging.mkdir()
        manifests = []
        for platform in MATRIX:
            folder = source / PLATFORM_DIRS[platform]
            names = {name for _, _, name in package_names(info["prefix"], platform)}
            if {path.name for path in folder.iterdir()} != names | METADATA:
                raise ValueError(f"Unexpected package set for {platform}")
            metadata = folder / "distribution.json"
            entries = json.loads(metadata.read_text(encoding="utf-8"))["packages"]
            if len(entries) != len(names) or {item["filename"] for item in entries} != names:
                raise ValueError(f"Unexpected manifest entries for {platform}")
            checksums = {}
            for line in (folder / "SHA256SUMS").read_text(encoding="ascii").splitlines():
                digest, name = line.split(maxsplit=1)
                if name in checksums:
                    raise ValueError(f"Duplicate checksum entry: {name}")
                checksums[name] = digest
            if checksums.keys() != names:
                raise ValueError(f"Unexpected checksums for {platform}")
            for name in sorted(names):
                path = folder / name
                if path.is_symlink() or not path.is_file() or sha256(path) != checksums[name]:
                    raise ValueError(f"Package checksum mismatch: {path}")
                shutil.copyfile(path, staging / name)
            manifests.append(metadata)

        manifest(info, staging, require_all=True, platform_manifests=manifests)
        manifest_path = staging / "distribution.json"
        report = json.loads(manifest_path.read_text(encoding="utf-8"))
        report.update(releaseTag=tag, sourceRevision=revision)
        for entry in report["packages"]:
            entry["signing"] = signing_status(staging / entry["filename"], entry["platform"],
                                              entry["format"], info["product"])
        for entry in report["packages"]:
            if entry["format"] == "all" and entry["platform"] != "Linux":
                entry["signing"]["bundledFormats"] = {
                    item["format"]: item["signing"] for item in report["packages"]
                    if item["platform"] == entry["platform"] and item["format"] != "all"
                }
                if entry["platform"] == "macOS":
                    entry["signing"]["notarized"] = False
        write_json(manifest_path, report)
        (staging / "RELEASE_NOTES.md").write_text(release_notes(info, tag, report), encoding="utf-8")
        staging.rename(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    for field in ("prefix", "product", "plugin-id", "tag", "revision"):
        parser.add_argument(f"--{field}", required=True)
    args = parser.parse_args()
    try:
        info = {"prefix": args.prefix, "product": args.product, "id": args.plugin_id, "version": read_version()}
        prepare(args.source, args.output, info, args.tag, args.revision)
    except (OSError, ValueError, KeyError, TypeError, struct.error, zipfile.BadZipFile, zlib.error) as error:
        parser.exit(1, f"prepare-release: {error}\n")


if __name__ == "__main__":
    main()
