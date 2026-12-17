#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract the MS-7B86 1.J5 firmware inputs used by the MS-7C02 port."""

import argparse
import hashlib
from io import BytesIO
from pathlib import Path
import struct
import sys
from zipfile import ZipFile

# Use the same AMD directory and microcode readers as the firmware build.
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "src/soc/amd/vermeer"))
from extract_microcode import amdfw, extract as microcode


ARCHIVE_SHA256 = "31d1c263bbf86de8ca82993a2446a121eeba5cbe20c7a8a94588a268488f9af8"
DONOR_SHA256 = "47e536fd5dde7756979b24865313986138b826c20075697876a4dcd931df8d0d"
# Keep the firmware directories and their targets at the original offsets.
# The two identification regions match the board's FMAP.
REGIONS = {
    "amdfw.bin": (0, 0x90f000),
    "MSI_ID.bin": (0x90f000, 0x1000),
    "MSI_TOP.bin": (0xffe000, 0x2000),
}
APCB_OFFSET = 0x5e4000  # MS-7B86 updatable APCB, see apcb_edit.h
APCB_SIZE = 0x1000


def read_rom(path):
    if not path.is_file() or path.stat().st_size != 16 << 20:
        raise ValueError(f"{path}: expected a raw 16 MiB MS-7B86 1.J5 image")
    return path.read_bytes()


def read_donor(path):
    if path.suffix.lower() != ".zip":
        return read_rom(path)
    if not path.is_file() or path.stat().st_size > 16 << 20:
        raise ValueError(f"{path}: expected the MSI 7B86v1J5.zip archive")
    archive = path.read_bytes()
    if hashlib.sha256(archive).hexdigest() != ARCHIVE_SHA256:
        raise ValueError("Expected the original 7B86v1J5.zip (SHA-256 mismatch)")
    with ZipFile(BytesIO(archive)) as source:
        return source.read("7B86v1J5/E7B86AMS.1J5")


def region(rom, name):
    offset, size = REGIONS[name]
    return rom[offset:offset + size]


def apcb(rom):
    block = rom[APCB_OFFSET:APCB_OFFSET + APCB_SIZE]
    magic, header, version, size = struct.unpack_from("<4sHHI", block)
    if magic != b"APCB" or header != 0x80 or version != 0x30 or not header <= size <= APCB_SIZE:
        raise ValueError("Invalid updatable APCB header")
    if sum(block[:size]) & 0xff:
        raise ValueError("Invalid updatable APCB checksum")
    return block


def extract(rom, saved):
    if hashlib.sha256(rom).hexdigest() != DONOR_SHA256:
        raise ValueError("Expected the unmodified E7B86AMS.1J5 donor (SHA-256 mismatch)")

    blobs = {name: region(rom, name) for name in REGIONS}
    firmware = blobs["amdfw.bin"]
    blobs["cpu_microcode_a212.bin"] = microcode(firmware, 0xa212)

    # Several families have APCBs. Select the sector the board driver writes,
    # never the first APCB signature or a type 0x68 recovery copy.
    entries = [e for d in amdfw.bios_dirs(firmware) for e in amdfw.dir_entries(firmware, d)
               if firmware[e] == 0x60 and
               struct.unpack_from("<IQ", firmware, e + 4) == (APCB_SIZE, APCB_OFFSET)]
    if len(entries) != 1:
        raise ValueError("Missing or ambiguous MS-7B86 APCB directory entry")
    blobs["apcb_stock.bin"] = apcb(firmware)

    # The controller driver expects the _PT_ header at the start of AMDFW.
    magic, length, checksum = struct.unpack_from("<4sII", firmware)
    if magic != b"_PT_" or length != 12 + 0x1c000 or sum(firmware[12:length]) != checksum:
        raise ValueError("Invalid Promontory xHCI firmware")
    blobs["promontory_xhci.bin"] = firmware[:length]

    if saved is not None:
        # Verify the same directory and board IDs in the user's saved 1.J5 dump.
        entry = entries[0]
        if (saved[entry:entry + 24] != rom[entry:entry + 24] or
                any(region(saved, n) != blobs[n] for n in ("MSI_ID.bin", "MSI_TOP.bin"))):
            raise ValueError("The saved profile must come from an MS-7B86 1.J5 dump")
        blobs["apcb_saved.bin"] = apcb(saved)
        size = struct.unpack_from("<I", blobs["apcb_saved.bin"], 8)[0]
        if blobs["apcb_saved.bin"][:size] == blobs["apcb_stock.bin"][:size]:
            raise ValueError("Saved profile is identical to stock")
    return blobs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("donor", type=Path, help="7B86v1J5.zip or raw E7B86AMS.1J5 file")
    parser.add_argument("output", type=Path, help="new directory outside the source tree")
    parser.add_argument("--saved-rom", type=Path, help="optional MS-7B86 1.J5 profile dump")
    args = parser.parse_args()
    try:
        saved = read_rom(args.saved_rom) if args.saved_rom else None
        blobs = extract(read_donor(args.donor), saved)
        args.output.mkdir(mode=0o700)
        manifest = []
        for name, data in blobs.items():
            (args.output / name).write_bytes(data)
            manifest.append(f"{hashlib.sha256(data).hexdigest()}  {name}\n")
        (args.output / "SHA256SUMS").write_text("".join(manifest), encoding="ascii")
    except (OSError, ValueError) as err:
        parser.error(str(err))
    print("".join(manifest), end="")


if __name__ == "__main__":
    main()
