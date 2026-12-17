/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/iomap.h>
#include <amdblocks/memmap.h>
#include <amdblocks/root_complex.h>
#include <cbmem.h>
#include <console/console.h>
#include <cpu/amd/mtrr.h>
#include <soc/apob.h>

void read_soc_memmap_resources(struct device *dev, unsigned long *idx)
{
	const uint64_t tom2 = get_top_of_mem_above_4gb();
	const uint32_t tom = get_top_of_mem_below_4gb();
	const uint32_t usable = cbmem_top();

	read_lower_soc_memmap_resources(dev, idx);
	if (usable < tom)
		reserved_ram_from_to(dev, (*idx)++, usable, tom);

	mmio_range(dev, (*idx)++, IOMMU_RESERVED_MMIO_BASE, IOMMU_RESERVED_MMIO_SIZE);

	if (tom2 <= 4ULL * GiB)
		return;

	/* Each hole can split one RAM range into three intervals. */
	struct range_entry entries[2 * VERMEER_MAX_HOLES + 1];
	struct memranges ranges;
	const struct range_entry *entry;
	const void *apob = (const void *)(uintptr_t)CONFIG_PSP_APOB_DRAM_ADDRESS;

	memranges_init_empty(&ranges, entries, ARRAY_SIZE(entries));
	if (!vermeer_get_dram_map(&ranges, apob, CONFIG_PSP_APOB_DRAM_SIZE, tom2)) {
		printk(BIOS_ERR, "Invalid APOB memory map, omitting RAM above 4 GiB\n");
		return;
	}

	memranges_each_entry(entry, &ranges) {
		const uint64_t base = range_entry_base(entry);
		const uint64_t end = range_entry_end(entry);

		if (range_entry_tag(entry) == IORESOURCE_RESERVE)
			reserved_ram_from_to(dev, (*idx)++, base, end);
		else
			ram_from_to(dev, (*idx)++, base, end);
	}
}
