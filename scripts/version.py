#!/usr/bin/env python3
"""Read, update, and verify the authoritative plug-in version."""

import argparse
import os
from pathlib import Path
import re
import tempfile


VERSION_FILE = Path(__file__).resolve().parents[1] / "VERSION"
STABLE = re.compile(r"(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})")


def parse(version):
    match = STABLE.fullmatch(version)
    if not match:
        raise ValueError(f"Expected a stable MAJOR.MINOR.PATCH version, got {version!r}")
    parts = tuple(map(int, match.groups()))
    if any(part > 255 for part in parts):
        raise ValueError("Each component must be within 0..255 for plug-in metadata")
    return parts


def read_version(path=VERSION_FILE):
    value = path.read_text(encoding="ascii").removesuffix("\n")
    parse(value)
    return value


def write_version(path, version):
    parse(version)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as pending:
        temporary = Path(pending.name)
    try:
        temporary.write_bytes((version + "\n").encode("ascii"))
        os.chmod(temporary, path.stat().st_mode & 0o777)
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("show")
    commands.add_parser("set").add_argument("version")
    commands.add_parser("bump").add_argument("component", choices=("major", "minor", "patch"))
    commands.add_parser("check-tag").add_argument("tag")
    args = parser.parse_args()

    try:
        old = read_version()
        if args.command == "show":
            print(old)
            return
        if args.command == "check-tag":
            expected = f"v{old}"
            if args.tag != expected:
                raise ValueError(f"Expected stable tag {expected}, got {args.tag!r}")
            print(f"{expected} matches VERSION (stable)")
            return
        if args.command == "set":
            new = args.version
        else:
            parts = list(parse(old))
            position = ("major", "minor", "patch").index(args.component)
            parts[position] += 1
            parts[position + 1:] = [0] * (2 - position)
            new = ".".join(map(str, parts))
        parse(new)
        if new == old:
            print(f"{old} -> {new} (unchanged)")
            return
        write_version(VERSION_FILE, new)
        print(f"{old} -> {new}")
    except (OSError, ValueError) as error:
        parser.exit(1, f"version: {error}\n")


if __name__ == "__main__":
    main()
