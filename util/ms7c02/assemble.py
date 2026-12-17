#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Assemble an MS-7C02 image offline. Never access a flash device."""

import argparse
import hashlib
from pathlib import Path
import subprocess


BANK = 1 << 24
SLOT = 1 << 21
HEADER = 704
SECTOR = 4096
PORTABLE_SHA = "d8ad7fe24a75b9e1da8a530c97bf6065223a9eb05c72597e75a38b7e9c901203"
H40_UPDATE_SHA = "665f01adf9ae713ff98970b8d78aa2b9950f48cbdd72cddc317f2611e90f8247"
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


def factory_bank(backup):
    if hashlib.sha256(backup).hexdigest() == H40_UPDATE_SHA:
        raise ValueError("Use the board's H.40 flash readback, not the MSI update file")

    # The two banks have different firmware directories. Check their order
    # and MSI identification without pinning board-specific NVRAM contents.
    headers = (
        (0x59f0a4, "c9685403954086ed414fb2f36c50ceef41b95be3a326141c9a8ca14f4912ff84"),
        (0x6010a4, "241380a24bd4b8fc225e2acdb59df464be613b19f835fdc7239f00765bd3d10d"),
    )
    for index, (offset, efs) in enumerate(headers):
        bank = backup[index * BANK:(index + 1) * BANK]
        if (not bank.startswith(b"$MSESGN$E7C02AMS.H40", offset) or
                not bank.startswith(b"$MS1E7C02AMSH40$", 0xffe7d8) or
                hashlib.sha256(bank[0x20000:0x20100]).hexdigest() != efs):
            raise ValueError(f"Expected MS-7C02 H.40 firmware in bank {index}")
    return backup[:BANK]


def check_build(tool, path, upper):
    # The monitor uses absolute flash addresses. Check the actual data
    # positions, including CBFS metadata, against update/update.h.
    cbfs = 0x931000
    listing = subprocess.check_output(
        [tool, path, "print", "-r", "COREBOOT", "-k"], text=True)
    entries = {}
    for line in listing.splitlines()[1:]:
        name, offset, kind, header, size, _ = line.split("\t")
        entries[name] = (kind, cbfs + int(offset, 0) + int(header, 0), int(size, 0))
    for stage in ("romstage", "ramstage", "payload"):
        if f"fallback/{stage}" not in entries:
            raise ValueError(f"Missing fallback/{stage}")
    for slot, start in (("a", 0x1b00000), ("b", 0x1d10000)):
        pos = start - BANK
        if entries.get(f"fallback/update-{slot}") != ("raw", pos, SLOT):
            raise ValueError(f"Incorrect location or size of update slot {slot}")
        if upper[pos:pos + SLOT] != b"\xff" * SLOT:
            raise ValueError(f"Update slot {slot} is not empty")


def reference_image(upper, backup, capsules):
    verify(upper, UPPER_SHA, "Upper bank")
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
        if capsules:
            slot = slot_image(capsules[index], capsule_sha)
        else:
            slot = backup[start:end]
        verify(slot, slot_sha, f"Payload slot {index}")
        image[start:end] = slot

    verify(image, IMAGE_SHA, "Full image")
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("upper", type=Path, help="16 MiB upper bank")
    parser.add_argument("backup", type=Path, help="32 MiB V36, V37 or H.40 flash readback")
    parser.add_argument("output", type=Path, help="new 32 MiB file")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--from-build", type=Path, metavar="CBFSTOOL",
                      help="check the current build with cbfstool and use the H.40 lower bank")
    mode.add_argument("--fallback-only", action="store_true",
                      help="keep the H.40 lower bank and boot the V7 fallback with empty slots")
    mode.add_argument("--capsules", nargs=2, type=Path, metavar=("V32", "V31"))
    args = parser.parse_args()
    try:
        upper = read_file(args.upper, BANK)
        backup = read_file(args.backup, 2 * BANK)
        if args.from_build:
            check_build(args.from_build, args.upper, upper)
            image = factory_bank(backup) + upper
        elif args.fallback_only:
            if hashlib.sha256(upper).hexdigest() not in (PORTABLE_SHA, UPPER_SHA):
                raise ValueError("Expected a verified empty-slot upper bank from reproduce.sh")
            image = factory_bank(backup) + upper
        else:
            image = reference_image(upper, backup, args.capsules)
        with args.output.open("xb") as out:
            out.write(image)
    except (OSError, ValueError, subprocess.CalledProcessError) as err:
        parser.error(str(err))
    print(hashlib.sha256(image).hexdigest(), args.output)


if __name__ == "__main__":
    main()
