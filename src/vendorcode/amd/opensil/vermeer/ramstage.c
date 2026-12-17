/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <console/console.h>
#include <cpu/amd/mtrr.h>
#include <device/device.h>
#include <string.h>

#include "../opensil.h"

/* Same layout as openSIL's MEMORY_HOLE_TYPES, see drivers/amd/opensil/memmap.c */
struct vermeer_hole {
	uint64_t base;
	uint64_t size;
	uint32_t type;
	uint32_t reserved;
} __packed;

#define APOB_MAX_HOLES 8
static struct vermeer_hole apob_holes[APOB_MAX_HOLES];

/*
 * APOB group 9 (fabric) / type 9 (system memory map), laid out on this board
 * (analysis/apob-2026-11-04.bin, entry at +0xf8): top of memory u64 at entry
 * +0x30, hole count u32 at +0x38, 24-byte holes from +0x40. 1.J5 lists the MMIO
 * hole (c0000000, type 0) and a PSP/SMU region at the top of DRAM above 4 GiB
 * (43f300000 + d00000, type 2) that stock reserves in e820. Reporting the latter
 * as RAM let EDK2 allocate there and its pools got overwritten (2026-11-03).
 */
static uint32_t read_apob_holes(uint64_t *top)
{
	const uint8_t *apob = (const uint8_t *)(uintptr_t)CONFIG_PSP_APOB_DRAM_ADDRESS;
	uint32_t size, offset;

	if (memcmp(apob, "APOB", 4))
		return 0;
	memcpy(&size, apob + 8, 4);
	memcpy(&offset, apob + 12, 4);
	if (size > CONFIG_PSP_APOB_DRAM_SIZE)
		size = CONFIG_PSP_APOB_DRAM_SIZE;
	while (offset + 0x40 <= size) {
		uint32_t hdr[4];
		memcpy(hdr, apob + offset, sizeof(hdr));
		if (hdr[3] < 16 || offset + hdr[3] > size)
			break;
		if (hdr[0] == 9 && hdr[1] == 9) {
			uint32_t count;
			memcpy(top, apob + offset + 0x30, 8);
			memcpy(&count, apob + offset + 0x38, 4);
			if (count > APOB_MAX_HOLES || 0x40 + count * 24 > hdr[3])
				return 0;
			memcpy(apob_holes, apob + offset + 0x40, count * 24);
			return count;
		}
		offset += hdr[3];
	}
	return 0;
}

void opensil_get_hole_info(uint32_t *n_holes, uint64_t *top_of_mem, void **hole_info)
{
	uint64_t apob_top = 0;

	*top_of_mem = get_top_of_mem_above_4gb();
	*n_holes = read_apob_holes(&apob_top);
	*hole_info = apob_holes;
	printk(BIOS_DEBUG, "Vermeer: DRAM above 4 GiB ends at 0x%llx, APOB top 0x%llx, %u holes\n",
	       *top_of_mem, apob_top, *n_holes);
	for (uint32_t i = 0; i < *n_holes; i++)
		printk(BIOS_INFO, "Vermeer: APOB memory hole %u: 0x%llx + 0x%llx type %u\n", i,
		       apob_holes[i].base, apob_holes[i].size, apob_holes[i].type);
	if (CONFIG(VERMEER_TEST_NO_HIGH_RAM)) {
		/* Test: keep the payload below 4 GiB (EDK2 pool corruption, 2026-11-03). */
		*hole_info = NULL;
		printk(BIOS_WARNING, "Vermeer: TEST - DRAM above 4 GiB NOT reported\n");
	}
}

const char *opensil_get_hole_info_type(uint32_t type)
{
	return type == 0 ? "MMIO" : "Reserved";
}

void opensil_fill_fadt(acpi_fadt_t *fadt)
{
}

unsigned long add_opensil_acpi_table(unsigned long current, acpi_rsdp_t *rsdp)
{
	return current;
}

void setup_opensil(void)
{
}

/*
 * The timepoints are where openSIL does silicon init: PCIe/DXIO training, NBIO, CCX,
 * FCH and USB/SATA setup. Nothing is done here yet, so only what the ABL and PSP set up
 * before reset is configured.
 */
void opensil_xSIM_timepoint_1(void)
{
	printk(BIOS_WARNING, "Vermeer: no silicon init at timepoint 1 (TODO)\n");
}

void opensil_xSIM_timepoint_2(void)
{
}

void opensil_xSIM_timepoint_3(void)
{
}
