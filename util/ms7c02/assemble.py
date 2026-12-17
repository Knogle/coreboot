#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reconstruct the archived MS-7C02 image offline. Never access a flash device."""

import argparse
import hashlib
from pathlib import Path


BANK = 1 << 24
SLOT = 1 << 21
HEADER = 704
SECTOR = 4096
LOWER_SHA = "67608d4b552fc0faa294ae5fb5f54fe80bcfa620bbcc6d14d1c493b18b30d821"
UPPER_SHA = "b1a3f0c2fbd21455884dfd7d1874eb4afadb2506f2058012462ca5f06cf22426"
IMAGE_SHA = "1b8931eb3181bde2b53f38f2352d1d656b0aea2065c5656c14a23a9ee29eeeb4"


def verify(data, expected, label):
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError(f"{label} differs from the V37 reference")


def read_file(path, size=None):
    if not path.is_file() or (size and path.stat().st_size != size):
        raise ValueError(f"Expected a regular file of the correct size at {path}")
    return path.read_bytes()


def slot_image(path, digest):
    data = read_file(path)
    verify(data, digest, path.name)
    return (data[:HEADER].ljust(SECTOR, b"\xff") + data[HEADER:]).ljust(SLOT, b"\xff")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("upper", type=Path, help="16 MiB upper.rom from reproduce.sh")
    parser.add_argument("backup", type=Path, help="32 MiB V36/V37 readback, or H.40 with --capsules")
    parser.add_argument("output", type=Path, help="new 32 MiB file")
    parser.add_argument("--capsules", nargs=2, type=Path, metavar=("V32", "V31"))
    args = parser.parse_args()
    upper = read_file(args.upper, BANK)
    verify(upper, UPPER_SHA, "Upper bank")
    backup = read_file(args.backup, 2 * BANK)
    verify(backup[:BANK], LOWER_SHA, "Lower bank")
    image = bytearray(backup[:BANK] + upper)

    # The archived slot headers are signed. Pin the complete slots as well
    # as the final image. This tool cannot issue or accept new updates.
    slots = (
        (0x1b00000, "853153eaa1da108da6124a94d70444149b83d7063b90a4758fd7787f8b4a2f4a",
         "e87aad45a289d3cde66aca58c024c1411ac048c76fcccfdbedb9bc4f95d601c7"),
        (0x1d10000, "117ecc28380bf0ba3d19ab59c76c89a63c5f6e84c767543385a44136f14078b4",
         "765c8b915dd30e6715afd8400f5a1296f1585ddebb11e96ee69b1ba25511e4dd"),
    )
    for index, (start, capsule_sha, slot_sha) in enumerate(slots):
        end = start + SLOT
        if args.capsules:
            slot = slot_image(args.capsules[index], capsule_sha)
        else:
            slot = backup[start:end]
        verify(slot, slot_sha, f"Payload slot {index}")
        image[start:end] = slot

    verify(image, IMAGE_SHA, "Full image")
    with args.output.open("xb") as out:
        out.write(image)
    print(IMAGE_SHA, args.output)


if __name__ == "__main__":
    main()
