#!/usr/bin/env python3
"""Install and probe pinned official validator releases in a portable directory."""

import argparse
from pathlib import Path
import platform
import shutil
import stat
import subprocess
import tarfile
import tempfile
from urllib.request import urlopen
import zipfile

from distribution import require_pe_x64, sha256


PLUGINVAL = "v1.0.4"
CLAP_VALIDATOR = "0.4.1"
TOOLS = {
    "pluginval": ("Tracktion/pluginval", PLUGINVAL, {
        "Windows": ("pluginval_Windows.zip", "c08e61ce3b96db41636f8ec7e76f4c7e2c13ebdac7fa1b5a1f52b4f32ec715ab"),
        "Darwin": ("pluginval_macOS.zip", "3c4c533bda0c5059eea3ddaea752d757ee2025041f0f47e6bcb0e87f6082b29f"),
        "Linux": ("pluginval_Linux.zip", "c01c49d8063965c4c2dea8324468336768f5c9139e0b1caebde14c2400b55352"),
    }),
    "clap-validator": ("free-audio/clap-validator", CLAP_VALIDATOR, {
        "Windows": ("clap-validator-0.4.1-127-g152b982-windows.zip", "d935c3af0a45c3911ea2e900f4aa5d6709dac82bb485f0c4ce28648ab2cd0c10"),
        "Darwin": ("clap-validator-0.4.1-127-g152b982-macos-universal.zip", "bbec8cd7d18274e549d5d8c12ece3cec54be966129388dd2e742b9957f2ba9f1"),
        "Linux": ("clap-validator-0.4.1-127-g152b982-ubuntu-22.04.zip", "49edadcfb407ea0dd946ce418300e853fbd2660fa4b0d00e4f19ff8eef24ad90"),
    }),
}
CLAP_TARBALLS = {
    "Darwin": ("clap-validator-0.3.2-127-g152b982-macos-universal.tar.gz", "binaries/clap-validator"),
    "Linux": ("clap-validator-0.3.2-127-g152b982-ubuntu-22.04.tar.gz", "clap-validator"),
}


def extract_clap_tarball(archive, member_name, destination):
    with tarfile.open(archive, "r:gz") as payload:
        members = payload.getmembers()
        if len(members) != 1 or members[0].name != member_name or not members[0].isfile():
            raise ValueError(f"Unexpected TAR contents in {archive.name}")
        source = payload.extractfile(members[0])
        with source, destination.open("xb") as target:
            shutil.copyfileobj(source, target)


def executable(root, tool):
    name = tool + (".exe" if platform.system() == "Windows" else "")
    matches = [path for path in root.rglob(name) if path.is_file()]
    if len(matches) != 1:
        raise ValueError(f"Expected exactly one {name} in {root}")
    return matches[0]


def probe(path, tool):
    if platform.system() == "Windows":
        require_pe_x64(path)
    command = [str(path), "--help"]
    if tool == "pluginval" and platform.system() == "Linux" and shutil.which("xvfb-run"):
        command = ["xvfb-run", "-a", *command]
    check = subprocess.run(command, capture_output=True, timeout=30)
    if check.returncode:
        raise ValueError(f"{path} --help failed ({check.returncode}): {check.stderr!r}")


def install(root, tool, download, supplied_digest):
    system = platform.system()
    repository, tag, assets = TOOLS[tool]
    filename, expected = assets[system]
    if supplied_digest:
        supplied_digest = supplied_digest.lower()
        if len(supplied_digest) != 64 or any(char not in "0123456789abcdef" for char in supplied_digest):
            raise ValueError("Provide a 64-digit SHA-256 digest")
        if expected and expected != supplied_digest:
            raise ValueError("Supplied digest disagrees with the pinned SHA-256")
        expected = supplied_digest
    if download and expected is None:
        raise ValueError("Supply the trusted SHA-256 for an offline archive")
    destination = root.resolve() / tool / tag
    if destination.exists():
        path = executable(destination, tool)
        probe(path, tool)
        return path

    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as temp:
        archive = Path(temp) / filename
        if download:
            archive = download
        else:
            url = f"https://github.com/{repository}/releases/download/{tag}/{filename}"
            with urlopen(url, timeout=30) as source, archive.open("wb") as target:
                shutil.copyfileobj(source, target)
        digest = sha256(archive)
        if expected and digest != expected:
            raise ValueError(f"SHA-256 mismatch for {filename}: {digest}")
        print(f"{filename} SHA-256 {digest}", flush=True)

        with tempfile.TemporaryDirectory(dir=destination.parent) as stage:
            extract = Path(stage) / "payload"
            extract.mkdir()
            with zipfile.ZipFile(archive) as package:
                if package.testzip() is not None:
                    raise ValueError(f"CRC check failed for {filename}")
                for member in package.infolist():
                    mode = member.external_attr >> 16
                    entry = extract / member.filename
                    if not entry.resolve().is_relative_to(extract) or stat.S_ISLNK(mode):
                        raise ValueError(f"Unsafe ZIP member: {member.filename}")
                    path = Path(package.extract(member, extract))
                    if mode & 0o777 and platform.system() != "Windows":
                        path.chmod(mode & 0o777)
            # The pinned macOS and Linux releases wrap the executable in a tarball.
            if tool == "clap-validator" and system in CLAP_TARBALLS:
                archive_name, member_name = CLAP_TARBALLS[system]
                nested_archive = extract / archive_name
                extract_clap_tarball(nested_archive, member_name, extract / tool)
                nested_archive.unlink()
            path = executable(extract, tool)
            if platform.system() != "Windows":
                path.chmod(path.stat().st_mode | stat.S_IXUSR)
            probe(path, tool)
            relative = path.relative_to(extract)
            extract.rename(destination)
    return destination / relative


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool", choices=TOOLS)
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--archive", type=Path)
    parser.add_argument("--sha256", help="Trusted digest for an archive without a published checksum")
    args = parser.parse_args()
    try:
        print(install(args.root, args.tool, args.archive, args.sha256))
    except (OSError, ValueError, tarfile.TarError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        parser.exit(1, f"validator setup: {error}\n")


if __name__ == "__main__":
    main()
