#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build the AMDFW region for Vermeer from a vendor flash image.

AMD provides no amdfwtool configuration or public blobs for Vermeer, so the vendor's
EFS, PSP directories and BIOS directories are reused byte for byte. In every BIOS
directory reachable from the EFS, two entries are rewritten:

  0x61 APOB            destination -> coreboot's PSP_APOB_DRAM_ADDRESS
  0x62 BIOS reset image source/size/destination -> coreboot's bootblock

and the directory checksum is recomputed. Nothing else changes; the script checks that.
"""

import argparse
import struct
import sys

EFS_OFFSETS = (0xFA0000, 0xF20000, 0xE20000, 0xC20000, 0x820000, 0x020000)
EFS_SIG = 0x55AA55AA
MMIO_BASE = 0xFF000000

BIOS_COOKIES = (b"$BHD", b"$BL2")
BIOS_COMBO = b"2BHD"
BIOS_L2_PTR = 0x70

APOB = 0x61
BIOS_BIN = 0x62


def fletcher32(data):
	c0 = c1 = 0xFFFF
	words = struct.unpack("<%dH" % (len(data) // 2), data[: len(data) // 2 * 2])
	for i in range(0, len(words), 359):
		for w in words[i:i + 359]:
			c0 += w
			c1 += c0
		c0 = (c0 & 0xFFFF) + (c0 >> 16)
		c1 = (c1 & 0xFFFF) + (c1 >> 16)
	c0 = (c0 & 0xFFFF) + (c0 >> 16)
	c1 = (c1 & 0xFFFF) + (c1 >> 16)
	return (c1 << 16) | c0


def to_off(addr, size):
	if addr >= MMIO_BASE:
		addr -= MMIO_BASE
	elif addr & 0xFF000000 == 0xFF000000:
		addr &= 0xFFFFFF
	return addr if 0 <= addr < size else None


def find_efs(rom):
	for off in EFS_OFFSETS:
		if off + 0x50 <= len(rom) and struct.unpack_from("<I", rom, off)[0] == EFS_SIG:
			return off
	sys.exit("no EFS (55AA55AA) found in vendor image")


def bios_dirs(rom):
	"""Return the offsets of all BIOS directories referenced from the EFS."""
	efs = find_efs(rom)
	found = set()
	# EFS 0x18/0x1c/0x20: BIOS directories for the family 17h/19h generations,
	# 0x28: BIOS combo directory (newer generations).
	for field in (0x18, 0x1c, 0x20, 0x28):
		ptr = struct.unpack_from("<I", rom, efs + field)[0]
		off = to_off(ptr, len(rom))
		if off is None or off + 16 > len(rom):
			continue
		cookie = rom[off:off + 4]
		if cookie in BIOS_COOKIES:
			found.add(off)
		elif cookie == BIOS_COMBO:
			n = struct.unpack_from("<I", rom, off + 8)[0]
			for i in range(n):
				# combo entry: id_sel(4) id(4) lvl2_addr(8)
				ptr = struct.unpack_from("<Q", rom, off + 32 + i * 16 + 8)[0]
				sub = to_off(ptr, len(rom))
				if sub is not None and rom[sub:sub + 4] in BIOS_COOKIES:
					found.add(sub)
	# Level-2 BIOS directories hang off a type 0x70 entry.
	for d in list(found):
		for e in dir_entries(rom, d):
			if rom[e] == BIOS_L2_PTR:
				sub = to_off(struct.unpack_from("<Q", rom, e + 8)[0], len(rom))
				if sub is not None and rom[sub:sub + 4] in BIOS_COOKIES:
					found.add(sub)
	return sorted(found)


def dir_entries(rom, off):
	n = struct.unpack_from("<I", rom, off + 8)[0]
	return [(off + 16 + i * 24) for i in range(n)]


def patch(rom, bin_off, bin_size, bin_dest, apob_dest):
	dirs = bios_dirs(rom)
	if not dirs:
		sys.exit("no BIOS directory found")
	patched = []
	for d in dirs:
		cksum = struct.unpack_from("<I", rom, d + 4)[0]
		n = struct.unpack_from("<I", rom, d + 8)[0]
		if fletcher32(rom[d + 8:d + 16 + n * 24]) != cksum:
			sys.exit(f"BIOS directory at {d:#x}: bad checksum in vendor image")
		seen = set()
		for e in dir_entries(rom, d):
			etype = rom[e]
			size, src, dst = struct.unpack_from("<IQQ", rom, e + 4)
			if etype == APOB:
				struct.pack_into("<Q", rom, e + 16, apob_dest)
				seen.add(etype)
			elif etype == BIOS_BIN:
				flags = rom[e + 2]
				if flags & 0x08:
					sys.exit(f"{d:#x}: vendor 0x62 entry is compressed, unexpected")
				# Keep the vendor's addressing mode for the source pointer.
				new_src = (MMIO_BASE | bin_off) if src >= MMIO_BASE else bin_off
				struct.pack_into("<IQQ", rom, e + 4, bin_size, new_src, bin_dest)
				seen.add(etype)
		if not seen:
			print(f"    BIOS directory at {d:#x}: no 0x61/0x62 entries, left as is")
			continue
		if seen != {APOB, BIOS_BIN}:
			sys.exit(f"BIOS directory at {d:#x} has only one of the 0x61/0x62 entries")
		struct.pack_into("<I", rom, d + 4, fletcher32(rom[d + 8:d + 16 + n * 24]))
		print(f"    patched BIOS directory at {d:#x} ({n} entries)")
		patched.append(d)
	if not patched:
		sys.exit("no BIOS directory with a 0x62 entry found")
	return patched


def main():
	ap = argparse.ArgumentParser(description=__doc__)
	ap.add_argument("--vendor", required=True)
	ap.add_argument("--size", required=True, type=lambda x: int(x, 0))
	ap.add_argument("--bios-bin", required=True)
	ap.add_argument("--bios-bin-offset", required=True, type=lambda x: int(x, 0))
	ap.add_argument("--bios-bin-region-size", required=True, type=lambda x: int(x, 0))
	ap.add_argument("--bios-bin-dest", required=True, type=lambda x: int(x, 0))
	ap.add_argument("--apob-dest", required=True, type=lambda x: int(x, 0))
	ap.add_argument("--output", required=True)
	a = ap.parse_args()

	vendor = open(a.vendor, "rb").read()
	if not 0 < a.size <= 16 << 20 or len(vendor) not in (a.size, 16 << 20):
		sys.exit(f"{a.vendor}: expected a 16 MiB image or a {a.size:#x}-byte AMDFW region")
	biosbin = open(a.bios_bin, "rb").read()
	if len(biosbin) > a.bios_bin_region_size:
		sys.exit(f"bootblock image ({len(biosbin):#x}) exceeds BIOS_BIN region")
	if (a.bios_bin_dest + len(biosbin)) & 0xFFFF:
		sys.exit("bootblock must end on a 64 KiB boundary (reset vector at end - 0x10)")
	if a.bios_bin_offset < a.size:
		sys.exit("BIOS_BIN region overlaps the vendor AMDFW region")

	rom = bytearray(vendor)
	dirs = patch(rom, a.bios_bin_offset, len(biosbin), a.bios_bin_dest, a.apob_dest)

	# Everything except the patched directory entries and checksums must be untouched.
	changed = [i for i in range(a.size) if rom[i] != vendor[i]]
	allowed = set()
	for d in dirs:
		allowed.update(range(d + 4, d + 8))
		for e in dir_entries(rom, d):
			if rom[e] in (APOB, BIOS_BIN):
				allowed.update(range(e + 4, e + 24))
	stray = [i for i in changed if i not in allowed]
	if stray:
		sys.exit(f"internal error: {len(stray)} unexpected byte changes, first at {stray[0]:#x}")

	open(a.output, "wb").write(rom[:a.size])
	print(f"    bootblock {len(biosbin):#x} bytes at flash {a.bios_bin_offset:#x} "
	      f"-> DRAM {a.bios_bin_dest:#x}, APOB -> {a.apob_dest:#x}, "
	      f"{len(changed)} bytes changed")


if __name__ == "__main__":
	main()
