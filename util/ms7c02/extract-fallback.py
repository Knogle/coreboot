#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Recover the known V7 fallback and report its EDK2 build path."""

import argparse
import hashlib
import lzma
from pathlib import Path
import re


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backup", type=Path, help="32 MiB V36 or V37 readback")
    parser.add_argument("output", type=Path, help="new UEFIPAYLOAD.fd file")
    args = parser.parse_args()
    if not args.backup.is_file() or args.backup.stat().st_size != 32 << 20:
        parser.error("Expected a complete 32 MiB readback")

    # The V36 and V37 fallback offsets can differ. The full SELF digest
    # identifies the archived payload before decompressing the CODE segment.
    data = args.backup.read_bytes()
    marker = bytes.fromhex("434f4445 00000001 00000038 00000000 00800000 000f9fe1")
    if data.count(marker) != 1:
        parser.error("Missing or ambiguous V7 fallback")
    start = data.index(marker)
    payload = data[start:start + 56 + 0xf9fe1]
    expected = "c06bdc66b526aed665aabb452584f17c1f9e5636eb75402a2283c5f8bd8e7687"
    if hashlib.sha256(payload).hexdigest() != expected:
        parser.error("Unexpected fallback SELF digest")
    fd = lzma.decompress(payload[56:], format=lzma.FORMAT_ALONE, memlimit=64 << 20)
    expected = "7618c3b3f6691dd2e9c8f90a85d86eb33ae2258bb99b765b46fe57faa77cd062"
    if hashlib.sha256(fd).hexdigest() != expected:
        parser.error("Unexpected V7 payload")
    path = re.search(rb"(/[ -~]+)/Build/UefiPayloadPkgX64/RELEASE_GCC/IA32/", fd)
    if not path:
        parser.error("No EDK2 workspace recorded")
    with args.output.open("xb") as out:
        out.write(fd)
    print(path[1].decode("ascii"))


if __name__ == "__main__":
    main()
