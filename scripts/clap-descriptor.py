#!/usr/bin/env python3
"""Read CLAP descriptor metadata in a process separate from validation."""

from ctypes import (CDLL, CFUNCTYPE, POINTER, Structure, c_bool, c_char_p,
                    c_uint32, c_void_p)
import json
import os
import sys


class Version(Structure):
    _fields_ = [(name, c_uint32) for name in ("major", "minor", "revision")]


class Entry(Structure):
    _fields_ = [
        ("version", Version),
        ("init", CFUNCTYPE(c_bool, c_char_p)),
        ("deinit", CFUNCTYPE(None)),
        ("get_factory", CFUNCTYPE(c_void_p, c_char_p)),
    ]


class Descriptor(Structure):
    _fields_ = [("clap_version", Version)] + [
        (name, c_char_p)
        for name in ("id", "name", "vendor", "url", "manual_url", "support_url", "version", "description")
    ]


class Factory(Structure):
    _fields_ = [
        ("count", CFUNCTYPE(c_uint32, c_void_p)),
        ("descriptor", CFUNCTYPE(POINTER(Descriptor), c_void_p, c_uint32)),
    ]


def descriptors(binary, bundle):
    library = CDLL(binary)
    entry = Entry.in_dll(library, "clap_entry")
    if not entry.init(os.fsencode(bundle)):
        raise ValueError(f"CLAP initialization failed: {bundle}")
    try:
        pointer = entry.get_factory(b"clap.plugin-factory")
        if not pointer:
            raise ValueError("Missing CLAP plug-in factory")
        factory = Factory.from_address(pointer)
        if factory.count(pointer) != 1:
            raise ValueError("Expected the library to expose exactly one CLAP plug-in")
        descriptor = factory.descriptor(pointer, 0).contents
        report = {key: (getattr(descriptor, key) or b"").decode("utf-8")
                  for key in ("id", "name", "version")}
        return report
    finally:
        entry.deinit()


if __name__ == "__main__":
    print(json.dumps(descriptors(*sys.argv[1:])))
