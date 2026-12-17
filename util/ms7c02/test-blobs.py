#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check local MS-7C02 firmware inputs and offline assembly without flashing."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def run(tool, *args, error=None):
    cmd = [sys.executable, "-I", Path(__file__).with_name(tool), *args]
    env = dict(os.environ, LC_ALL="C")
    result = subprocess.run(cmd, capture_output=True, text=True, env=env)
    if error is None:
        if result.returncode:
            raise RuntimeError(result.stderr)
    elif result.returncode != 2 or error not in result.stderr:
        raise RuntimeError(f"Expected rejection ({error}), got {result.stderr!r}")


def check(args, work):
    extract = "extract-blobs.py"
    blobs = work / "blobs"
    run(extract, args.donor, blobs)
    subprocess.run(["sha256sum", "--check", "SHA256SUMS"], cwd=blobs, check=True)
    run(extract, args.donor, blobs, error="File exists")
    run(extract, args.donor, work / "same", "--saved-rom", args.donor, error="identical")
    run(extract, args.backup, work / "wrong", error="16 MiB")
    bad = work / "bad.rom"
    donor = bytearray(args.donor.read_bytes())
    donor[0x5e4080] ^= 1
    bad.write_bytes(donor)
    run(extract, bad, work / "changed", error="SHA-256 mismatch")
    run(extract, args.donor, work / "saved", "--saved-rom", bad, error="APCB checksum")

    assemble = "assemble.py"
    image = work / "first.rom"
    fallback = "--fallback-only"
    run(assemble, args.upper, args.backup, image, fallback)
    run(assemble, args.upper, args.backup, image, fallback, error="File exists")
    full = image.read_bytes()
    bank = 16 << 20
    backup = args.backup.read_bytes()
    if full != backup[:bank] + args.upper.read_bytes():
        raise ValueError("Unexpected bank contents")
    for start in (0x1b00000, 0x1d10000):
        if full[start:start + (2 << 20)] != b"\xff" * (2 << 20):
            raise ValueError("Nonempty update slot")

    bad.write_bytes(backup[bank:] + backup[:bank])
    rejected = work / "rejected.rom"
    run(assemble, args.upper, bad, rejected, fallback, error="bank 0")
    run(assemble, args.donor, args.backup, rejected, fallback, error="upper bank")
    if rejected.exists():
        raise ValueError("Rejected inputs left an image")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("donor", type=Path)
    parser.add_argument("backup", type=Path)
    parser.add_argument("upper", type=Path)
    with tempfile.TemporaryDirectory() as work:
        check(parser.parse_args(), Path(work))
    print("MS-7C02 extraction and offline assembly passed")


if __name__ == "__main__":
    main()
