/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/amd_pci_util.h>
#include <amdblocks/smn.h>
#include <console/console.h>
#include <device/pci_def.h>
#include <types.h>
#include <soc/pci_windows.h>

/* 22 IO-APIC bridge routing entries (offsets 0x40..0x94, written by
   vermeer_init_interrupt_routing). 0..17 name their bridge through the device
   remap registers; 18 = 07.1 and 19 = 08.1 do too, 20/21 have none and are the
   fixed internal bridges 08.2/08.3 (read on the board, 2026-11-04). With only 18
   entries the internal bridges got no _PRT and Linux could not route INTx for
   the CPU xHCI, HD audio and SATA behind them. */
#define MAX_BRIDGES	22

/* Stock NBIO table and accessor add RBIndex (3) * 1 MiB on this board. */

#define SMN_DEVICE_REMAP_BASE_ADDR		(VERMEER_IOHC_MISC_SMN_BASE + 0xb8)
#define SMN_PCI_INTERRUPT_ROUTING_BASE_ADDR	(0x14300040U + VERMEER_NBIO_SMN_OFFSET)

/* Stock AmdNbioBaseSspPei copies the FCH location into both IOMMU levels
 * (writes 37664/37665 in the stock-emulation capture). This must not depend
 * on enabling the interrupt probe that originally performed these writes. */
static void vermeer_init_fch_location(void)
{
	const uint32_t source = VERMEER_IOHC_MISC_SMN_BASE + 0x7c;
	const uint32_t l1 = 0x15300024U + VERMEER_NBIO_SMN_OFFSET;
	const uint32_t l2 = 0x13f0112cU + VERMEER_NBIO_SMN_OFFSET;
	const uint32_t location = smn_read32(source);
	const uint32_t before_l1 = smn_read32(l1);
	const uint32_t before_l2 = smn_read32(l2);

	if (!location || location == UINT32_MAX ||
	    before_l1 == UINT32_MAX || before_l2 == UINT32_MAX) {
		printk(BIOS_ERR, "Vermeer FCH location: invalid IOHC/IOMMU register bank\n");
		return;
	}
	if (before_l1 != location)
		smn_write32(l1, location);
	if (before_l2 != location)
		smn_write32(l2, location);

	const uint32_t after_l1 = smn_read32(l1);
	const uint32_t after_l2 = smn_read32(l2);
	printk(BIOS_NOTICE, "Vermeer FCH location: IOHC=%08x L1 %08x->%08x L2 %08x->%08x\n",
	       location, before_l1, after_l1, before_l2, after_l2);
	if (after_l1 != location || after_l2 != location)
		printk(BIOS_ERR, "Vermeer FCH location: IOMMU read-back failed\n");
}

/* Unconditional rows at stock AmdNbioBaseSspPei 09e1e260..09e1e386.
 * Preflight the complete table so an unavailable bank cannot trigger writes.
 */
void vermeer_init_interrupt_routing(void)
{
	vermeer_init_fch_location();

	static const struct { uint8_t offset; uint32_t value; } routes[] = {
		{0x40, 0x100000}, {0x44, 0x110001}, {0x48, 0x120002},
		{0x4c, 0x130003}, {0x50, 0x100004}, {0x54, 0x110005},
		{0x58, 0x120006}, {0x5c, 0x130007}, {0x60, 0x0c0027},
		{0x64, 0x0d0026}, {0x68, 0x0e0025}, {0x6c, 0x0f0024},
		{0x70, 0x0c0023}, {0x74, 0x0d0022}, {0x78, 0x0e0021},
		{0x7c, 0x0f0020}, {0x90, 0x080030}, {0x94, 0x090031},
		{0x80, 0x0a0032}, {0x84, 0x0b0033}, {0x88, 0x080034},
		{0x8c, 0x090035},
	};
	uint32_t before[22];
	for (size_t i = 0; i < 22; i++) {
		const uint32_t reg = 0x14300000U + VERMEER_NBIO_SMN_OFFSET + routes[i].offset;
		before[i] = smn_read32(reg);
		if (before[i] == UINT32_MAX) {
			printk(BIOS_ERR, "Vermeer IRQ: bank unavailable at %08x; no routing writes\n", reg);
			return;
		}
	}
	for (size_t i = 0; i < 22; i++) {
		const uint32_t reg = 0x14300000U + VERMEER_NBIO_SMN_OFFSET + routes[i].offset;
		const uint32_t expected = (before[i] & ~0x001f0037U) | routes[i].value;
		smn_write32(reg, expected);
		const uint32_t after = smn_read32(reg);
		printk(BIOS_INFO, "Vermeer IRQ route [%08x] %08x -> %08x expected %08x\n",
		       reg, before[i], after, expected);
		if (after != expected) {
			printk(BIOS_ERR, "Vermeer IRQ: routing readback failed\n");
			return;
		}
	}
}

union iohc_nb_prog_device_remap {
	struct {
		uint32_t fn_num	  :  3; /* [ 2.. 0] */
		uint32_t dev_num  :  5; /* [ 7.. 3] */
		uint32_t reserved_8_31	: 24; /* [31.. 8] */
	};
	uint32_t raw;
};

union ioapic_br_irq_routing {
	struct {
		uint32_t intr_grp  :  3; /* [ 2.. 0] */
		uint32_t reserved_3	:  1; /* [ 3.. 3] */
		uint32_t intr_swz  :  2; /* [ 5.. 4] */
		uint32_t reserved_6_15	: 10; /* [15.. 6] */
		uint32_t intr_map  :  5; /* [20..16] */
		uint32_t reserved_21_31	: 11; /* [31..21] */
	};
	uint32_t raw;
};

const struct pci_routing_info *get_pci_routing_table(size_t *entries)
{
	static bool table_initialized;
	static struct pci_routing_info routing_table[MAX_BRIDGES];

	union iohc_nb_prog_device_remap dev_remap;
	union ioapic_br_irq_routing ioapic_routing;

	if (table_initialized) {
		*entries = MAX_BRIDGES;
		return routing_table;
	}

	/*
	 * As on Phoenix, the logical and physical bridge numbers map 1:1, which may not be
	 * the case for other SoCs.
	 */
	for (size_t i = 0; i < MAX_BRIDGES; ++i) {
		dev_remap.raw = smn_read32(SMN_DEVICE_REMAP_BASE_ADDR
			+ sizeof(uint32_t) * i);
		routing_table[i].devfn = (dev_remap.dev_num << 3) | dev_remap.fn_num;
		if (i >= 20 && !dev_remap.raw)
			routing_table[i].devfn = PCI_DEVFN(8, i - 18);	/* 08.2, 08.3 */
	}

	for (size_t i = 0; i < MAX_BRIDGES; ++i) {
		ioapic_routing.raw = smn_read32(SMN_PCI_INTERRUPT_ROUTING_BASE_ADDR
			+ sizeof(uint32_t) * i);
		routing_table[i].group = ioapic_routing.intr_grp;
		routing_table[i].swizzle = ioapic_routing.intr_swz;
		routing_table[i].bridge_irq = ioapic_routing.intr_map;
		printk(BIOS_DEBUG, "%02x.%x: group: %u, swizzle: %u, irq: %u\n",
		       PCI_SLOT(routing_table[i].devfn),
		       PCI_FUNC(routing_table[i].devfn),
		       routing_table[i].group,
		       routing_table[i].swizzle,
		       routing_table[i].bridge_irq);
	}
	table_initialized = true;

	*entries = MAX_BRIDGES;
	return routing_table;
}
