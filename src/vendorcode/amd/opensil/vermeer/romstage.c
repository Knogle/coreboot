/* SPDX-License-Identifier: GPL-2.0-only */

#include <console/console.h>
#include <cpu/amd/mtrr.h>
#include <inttypes.h>

#include "../opensil.h"

uintptr_t opensil_get_low_usable_dram_address(void)
{
	/*
	 * The ABL programs TOP_MEM (MSR C001_001A) from the memory training result before
	 * the x86 cores are released. Vermeer has no integrated graphics, so there is no UMA
	 * carve-out below it.
	 */
	uintptr_t low_usable_dram_addr = get_top_of_mem_below_4gb();

	printk(BIOS_DEBUG, "Vermeer: low usable DRAM ends at 0x%" PRIxPTR "\n",
	       low_usable_dram_addr);

	return low_usable_dram_addr;
}
