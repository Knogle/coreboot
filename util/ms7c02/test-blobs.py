#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check local MS-7C02 firmware inputs and offline assembly without flashing."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from zipfile import ZipFile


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
    run(extract, "--check", blobs)
    raw = args.donor
    if raw.suffix.lower() == ".zip":
        with ZipFile(raw) as source:
            raw = work / "E7B86AMS.1J5"
            raw.write_bytes(source.read("7B86v1J5/E7B86AMS.1J5"))
        copy = work / "from-rom"
        run(extract, raw, copy)
        for path in blobs.iterdir():
            if path.read_bytes() != (copy / path.name).read_bytes():
                raise ValueError(f"Archive differs from raw extraction for {path.name}")
        corrupt = work / "bad.zip"
        corrupt.write_bytes(b"bad")
        run(extract, corrupt, work / "rejected-zip", error="SHA-256 mismatch")
    run(extract, "--check", raw)
    (blobs / "MSI_TOP.bin").write_bytes(bytes(8192))
    run(extract, "--check", blobs, error="MSI_TOP.bin")
    run(extract, args.donor, work / "same", "--saved-rom", raw, error="identical")
    run(extract, args.backup, work / "wrong", error="16 MiB")
    bad = work / "bad.rom"
    donor = bytearray(raw.read_bytes())
    donor[0x5e4080] ^= 1
    bad.write_bytes(donor)
    run(extract, bad, work / "changed", error="SHA-256 mismatch")
    run(extract, args.donor, work / "saved", "--saved-rom", bad, error="APCB checksum")

    assemble = "assemble.py"
    image = work / "first.rom"
    mode = ["--from-build", args.cbfstool] if args.cbfstool else ["--fallback-only"]
    run(assemble, args.upper, args.backup, image, *mode)
    run(assemble, args.upper, args.backup, image, *mode, error="File exists")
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
    run(assemble, args.upper, bad, rejected, *mode, error="bank 0")
    run(assemble, raw, args.backup, rejected, "--fallback-only", error="upper bank")
    if args.cbfstool:
        bad.write_bytes(full[bank:])
        with bad.open("r+b") as upper:
            upper.seek(0x1b00000 - bank)
            upper.write(b"X")
        run(assemble, bad, args.backup, rejected, *mode, error="slot a is not empty")
        if full != args.image.read_bytes():
            raise ValueError("Full image differs from the make output")
    if rejected.exists():
        raise ValueError("Rejected inputs left an image")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("donor", type=Path)
    parser.add_argument("backup", type=Path)
    parser.add_argument("upper", type=Path)
    parser.add_argument("--cbfstool", type=Path, help="check the current make output")
    parser.add_argument("--image", type=Path, help="32 MiB ms7c02.rom produced by make")
    args = parser.parse_args()
    if bool(args.cbfstool) != bool(args.image):
        parser.error("specify --cbfstool and --image together")
    with tempfile.TemporaryDirectory() as work:
        check(args, Path(work))
    print("MS-7C02 extraction and offline assembly passed")


if __name__ == "__main__":
    main()
