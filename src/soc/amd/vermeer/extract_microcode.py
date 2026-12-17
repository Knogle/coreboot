#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract one CPU's raw microcode patch from checksum-verified BIOS directories."""

import argparse
import importlib.util
from pathlib import Path
import struct

spec = importlib.util.spec_from_file_location("patch_amdfw", Path(__file__).with_name("patch_amdfw.py"))
amdfw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(amdfw)


def extract(rom, revision):
    patches = set()
    for directory in amdfw.bios_dirs(rom):
        entries = amdfw.dir_entries(rom, directory)
        end = directory + 16 + len(entries) * 24
        expected = struct.unpack_from("<I", rom, directory + 4)[0]
        if end > len(rom) or amdfw.fletcher32(rom[directory + 8:end]) != expected:
            raise ValueError(f"invalid BIOS directory checksum at {directory:#x}")
        for entry in entries:
            if rom[entry] != 0x66:
                continue
            size, address = struct.unpack_from("<IQ", rom, entry + 4)
            mode = address >> 62
            address &= (1 << 62) - 1
            offset = amdfw.to_off(address + (directory if mode in (2, 3) else 0), len(rom))
            if offset is None or size < 32 or offset + size > len(rom):
                raise ValueError("microcode entry outside vendor image")
            patch = rom[offset:offset + size]
            if struct.unpack_from("<H", patch, 0x18)[0] == revision:
                if rom[entry + 2] & 8:
                    raise ValueError("compressed microcode is unsupported")
                patches.add(patch)
    if len(patches) != 1:
        raise ValueError(f"expected one unique patch for {revision:04x}, found {len(patches)}")
    return patches.pop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vendor", required=True)
    parser.add_argument("--revision", required=True, type=lambda value: int(value, 0))
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    patch = extract(Path(args.vendor).read_bytes(), args.revision)
    Path(args.output).write_bytes(patch)
    patch_id = struct.unpack_from("<I", patch, 4)[0]
    print(f"Microcode {args.revision:04x}: patch {patch_id:#010x}, {len(patch):#x} bytes")


if __name__ == "__main__":
    main()
