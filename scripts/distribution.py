"""Common package layout and validation records for this plug-in."""

import hashlib
import json
import os
from pathlib import Path
import platform
import stat
import struct
import subprocess

from version import read_version


ROOT = Path(__file__).resolve().parents[1]
SUFFIX = {"VST3": ".vst3", "AU": ".component", "CLAP": ".clap", "LV2": ".lv2"}
MATRIX = {"Windows": ("VST3", "CLAP"), "macOS": ("VST3", "AU", "CLAP"),
          "Linux": ("VST3", "CLAP", "LV2")}
DIRECTORIES = {"VST3": "VST3", "AU": "Components", "CLAP": "CLAP"}


def read_build(build, config):
    info = json.loads((build / f"neonsun-{config}.json").read_text(encoding="utf-8"))
    native = {"Windows": "Windows", "Darwin": "macOS", "Linux": "Linux"}[platform.system()]
    if info["version"] != read_version() or info["platform"] != native:
        raise ValueError("Build metadata must match VERSION and the native platform")
    return info


def artifact(root, info, fmt):
    return root / fmt / (info["product"] + SUFFIX[fmt])


def require_pe_x64(path):
    with path.open("rb") as stream:
        header = stream.read(64)
        if header[:2] != b"MZ" or len(header) != 64:
            raise ValueError(f"Invalid PE image: {path}")
        stream.seek(struct.unpack_from("<I", header, 60)[0])
        if stream.read(6) != b"PE\0\0\x64\x86":
            raise ValueError(f"Expected an x86-64 PE image: {path}")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(path):
    if not path.exists():
        raise ValueError(f"Missing payload: {path}")
    items = [path]
    if path.is_dir():
        items.extend(sorted(path.rglob("*")))
    result = {}
    for item in items:
        relative = item.relative_to(path.parent).as_posix()
        if item.is_symlink():
            link = os.readlink(item)
            if Path(link).is_absolute() or not item.resolve().is_relative_to(path.resolve()):
                raise ValueError(f"External symlink: {item}")
            result[relative] = ["symlink", link]
        elif item.is_file():
            result[relative] = ["file", sha256(item)]
            if os.name == "posix":
                result[relative].append(stat.S_IMODE(item.stat().st_mode))
        elif item.is_dir():
            result[relative] = ["directory"]
        else:
            raise ValueError(f"Unexpected filesystem entry: {item}")
    return result


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def run(*command, **kwargs):
    print(subprocess.list2cmdline([str(arg) for arg in command]), flush=True)
    return subprocess.run(command, check=True, timeout=300, **kwargs)
