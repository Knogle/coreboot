/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpigen.h>
#include <amdblocks/alib.h>
#include <amdblocks/data_fabric.h>
#include <amdblocks/ioapic.h>
#include <amdblocks/root_complex.h>
#include <arch/ioapic.h>
#include <console/console.h>
#include <cpu/amd/mtrr.h>
#include <device/device.h>
#include <device/pci.h>
#include <soc/iomap.h>
#include <soc/pci_windows.h>
#include <static.h>
#include <stdint.h>
#include "chip.h"

static void root_complex_fill_ssdt(const struct device *device)
{
}

static const char *gnb_acpi_name(const struct device *dev)
{
	return "GNB";
}

struct device_operations vermeer_root_complex_operations = {
	/* The root complex has no PCI BARs implemented, so there's no need to call
	   pci_dev_read_resources for it */
	.read_resources		= noop_read_resources,
	.set_resources		= noop_set_resources,
	.enable_resources	= pci_dev_enable_resources,
	.acpi_name		= gnb_acpi_name,
	.acpi_fill_ssdt		= root_complex_fill_ssdt,
};

static struct domain_iohc_info iohc_info[] = {
	[0] = {
		.fabric_id = IOMS0_FABRIC_ID,
		.misc_smn_base = VERMEER_IOHC_MISC_SMN_BASE,
	},
};

/*
 * Vermeer's client I/O die has a single IOHC, but its fabric ID differs from Cezanne's.
 * Take it from the DF PCI config map entry that the ABL set up for bus 0.
 */
static void vermeer_find_iohc_fabric_id(void)
{
	static bool done;
	union df_pci_cfg_map map;

	if (done)
		return;
	done = true;

	for (unsigned int i = 0; i < DF_PCI_CFG_MAP_COUNT; i++) {
		map.raw = data_fabric_broadcast_read32(DF_PCI_CFG_MAP(i));
		printk(BIOS_DEBUG, "DF PCI_CFG_MAP%u: 0x%08x (fabric id %u, bus %02x-%02x)\n",
		       i, map.raw, map.dst_fabric_id, map.bus_num_base, map.bus_num_limit);
		if (map.re && map.we && map.bus_num_base == 0 &&
		    iohc_info[0].fabric_id == IOMS0_FABRIC_ID) {
			iohc_info[0].fabric_id = map.dst_fabric_id;
		}
	}
	for (unsigned int i = 0; i < DF_MMIO_REG_SET_COUNT; i++)
		printk(BIOS_DEBUG, "DF MMIO%u: base 0x%08x limit 0x%08x ctrl 0x%08x\n", i,
		       data_fabric_broadcast_read32(DF_MMIO_BASE(i)),
		       data_fabric_broadcast_read32(DF_MMIO_LIMIT(i)),
		       data_fabric_broadcast_read32(DF_MMIO_CONTROL(i)));
	printk(BIOS_INFO, "Vermeer: IOHC fabric ID %u\n", iohc_info[0].fabric_id);
}

const struct domain_iohc_info *get_iohc_info(size_t *count)
{
	vermeer_find_iohc_fabric_id();
	*count = ARRAY_SIZE(iohc_info);
	return iohc_info;
}

__weak bool vermeer_above_4g_window(void)
{
	return false;
}

/* ABL initializes DRAM and config-space routing, but leaves PCI windows disabled. */
void vermeer_init_pci_windows(struct device *domain)
{
	const int fabric_id = get_iohc_fabric_id(domain);
	int free_io = -1;
	bool have_io = false, have_mmio = false;

	if (fabric_id < 0)
		die("Vermeer: no IOHC for PCI windows\n");

	for (unsigned int i = 0; i < DF_IO_REG_COUNT; i++) {
		union df_io_base base = { .raw = data_fabric_broadcast_read32(DF_IO_BASE(i)) };
		union df_io_limit limit = { .raw = data_fabric_broadcast_read32(DF_IO_LIMIT(i)) };
		printk(BIOS_DEBUG, "DF IO%u: base 0x%08x limit 0x%08x\n", i,
		       base.raw, limit.raw);
		if (!base.re && !base.we && free_io < 0)
			free_io = i;
		if (base.re && base.we && limit.dst_fabric_id == fabric_id)
			have_io = true;
	}
	for (unsigned int i = 0; i < DF_MMIO_REG_SET_COUNT; i++) {
		union df_mmio_control ctrl = {
			.raw = data_fabric_broadcast_read32(DF_MMIO_CONTROL(i))
		};
		if (ctrl.re && ctrl.we && !ctrl.np && ctrl.dst_fabric_id == fabric_id)
			have_mmio = true;
	}

	if (!have_io) {
		union df_io_base base = { .re = 1, .we = 1, .io_base = 0 };
		union df_io_limit limit = { .dst_fabric_id = fabric_id, .io_limit = 0xf };
		if (free_io < 0)
			die("Vermeer: no free DF I/O window\n");
		data_fabric_broadcast_write32(DF_IO_LIMIT(free_io), limit.raw);
		data_fabric_broadcast_write32(DF_IO_BASE(free_io), base.raw);
		if (data_fabric_broadcast_read32(DF_IO_BASE(free_io)) != base.raw ||
		    data_fabric_broadcast_read32(DF_IO_LIMIT(free_io)) != limit.raw)
			die("Vermeer: DF I/O window readback failed\n");
		printk(BIOS_INFO, "Vermeer: DF IO%d routes 0-ffff to fabric ID %d\n",
		       free_io, fabric_id);
	}
	if (!have_mmio) {
		/*
		 * Stock 1.J5 after DXE (read back on hardware vs. the emulated stock boot,
		 * 2026-11-04): D18F0x200.. = c000-efff, f800-febf, fed0-fed0 and
		 * 0x100_0000_0000-0x7fc_ffff_ffff, all RE|WE to the IOHC. 0xfec00000-0xfecfffff
		 * and 0xfed10000-0xffffffff (IOAPIC, LAPIC/interrupt messages 0xfee00000) are
		 * deliberately NOT routed to PCIe. The earlier single c0000000-feffffff window
		 * (stock's PEI-time value) covered the interrupt range. The PSP (fd200000)
		 * and SMU (fd000000) ranges stay inside f800-febf.
		 */
		const struct { uint64_t base, limit; } win[] = {
			{ get_top_of_mem_below_4gb(), 0xefffffff },
			{ 0xf8000000, 0xfebfffff },
			{ 0xfed00000, 0xfed0ffff },
			/* Stock's fourth window. Only large BARs are placed in it. */
			{ 0x10000000000ull, 0x7fcffffffffull },
		};
		const size_t windows = ARRAY_SIZE(win) - (vermeer_above_4g_window() ? 0 : 1);
		union df_mmio_control ctrl = { .re = 1, .we = 1, .dst_fabric_id = fabric_id };
		unsigned int slot = 0;
		for (size_t w = 0; w < windows; w++) {
			const uint32_t base = win[w].base >> DF_MMIO_SHIFT;
			const uint32_t limit = win[w].limit >> DF_MMIO_SHIFT;
			while (slot < DF_MMIO_REG_SET_COUNT) {
				union df_mmio_control c = {
					.raw = data_fabric_broadcast_read32(DF_MMIO_CONTROL(slot))
				};
				if (!c.re && !c.we)
					break;
				slot++;
			}
			if (slot >= DF_MMIO_REG_SET_COUNT || win[w].base > win[w].limit ||
			    (win[w].base & 0xffff))
				die("Vermeer: cannot create DF MMIO window %zu\n", w);
			data_fabric_broadcast_write32(DF_MMIO_BASE(slot), base);
			data_fabric_broadcast_write32(DF_MMIO_LIMIT(slot), limit);
			/* Enable only after both endpoints are installed. */
			data_fabric_broadcast_write32(DF_MMIO_CONTROL(slot), ctrl.raw);
			if (data_fabric_broadcast_read32(DF_MMIO_BASE(slot)) != base ||
			    data_fabric_broadcast_read32(DF_MMIO_LIMIT(slot)) != limit ||
			    data_fabric_broadcast_read32(DF_MMIO_CONTROL(slot)) != ctrl.raw)
				die("Vermeer: DF MMIO window readback failed\n");
			printk(BIOS_INFO, "Vermeer: DF MMIO%u routes %llx-%llx to fabric ID %d\n",
			       slot, (unsigned long long)win[w].base,
			       (unsigned long long)win[w].limit, fabric_id);
			slot++;
		}
	}
}

static const struct non_pci_mmio_reg non_pci_mmio[] = {
	{ 0x2d8, 0xfffffff00000ull,   1 * MiB, NON_PCI_RES_IDX_AUTO },
	{ 0x2e0, 0xfffffff00000ull,   1 * MiB, NON_PCI_RES_IDX_AUTO },
	{ 0x2e8, 0xfffffff00000ull,   1 * MiB, NON_PCI_RES_IDX_AUTO },
	/* The hardware has a 256 byte alignment requirement for the IOAPIC MMIO base, but we
	   tell the FSP to configure a 4k-aligned base address and this is reported as 4 KiB
	   resource. */
	{ 0x2f0, 0xffffffffff00ull,   4 * KiB, IOMMU_IOAPIC_IDX },
	{ 0x2f8, 0xfffffff00000ull,   1 * MiB, NON_PCI_RES_IDX_AUTO },
	{ 0x300, 0xfffffff00000ull,   1 * MiB, NON_PCI_RES_IDX_AUTO },
	{ 0x308, 0xfffffffff000ull,   4 * KiB, NON_PCI_RES_IDX_AUTO },
	{ 0x318, 0xfffffff80000ull, 512 * KiB, NON_PCI_RES_IDX_AUTO },
};

const struct non_pci_mmio_reg *get_iohc_non_pci_mmio_regs(size_t *count)
{
	*count = ARRAY_SIZE(non_pci_mmio);
	return non_pci_mmio;
}
