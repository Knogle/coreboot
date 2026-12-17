/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Write the stock 1.J5 value into the PCI config registers the 2026-11-04 read-back
 * found different (IOMMU register base, LPC decode/config, DF F0/F4 odd ones), one at
 * a time with an interrupt probe after each. Root-port bus numbers and BARs are
 * left alone.
 */

#include <bootstate.h>
#include <console/console.h>
#include <device/pci_ops.h>
#include <soc/irq_probe.h>
#include <stdio.h>
#include <types.h>

static const struct { uint8_t dev, fn; uint16_t reg; uint32_t val; } pci_stock[] = {
	{ 0x00, 2, 0x044, 0xfeb80001 },	/* IOMMU MMIO base + enable */
	{ 0x14, 3, 0x044, 0x0003c040 },	/* LPC IO decode 1 */
	{ 0x14, 3, 0x048, 0x0320ff07 },	/* LPC IO decode 2 */
	{ 0x14, 3, 0x064, 0x0a001640 },	/* LPC wide IO 0 */
	{ 0x14, 3, 0x074, 0x00000008 },	/* LPC alt wide IO */
	{ 0x14, 3, 0x078, 0x00000290 },
	{ 0x14, 3, 0x090, 0x000003e0 },	/* LPC wide IO 1 */
	{ 0x14, 3, 0x0a4, 0x0000012f },
	{ 0x14, 3, 0x0b8, 0x3fed0004 },
	{ 0x18, 0, 0x0c4, 0x01fff004 },	/* DF IO limit */
	{ 0x18, 0, 0x3f0, 0x00000001 },
	{ 0x18, 4, 0x05c, 0x00040085 },
};

static void pci_stock_apply(void *unused)
{
	char where[48];

	for (size_t i = 0; i < ARRAY_SIZE(pci_stock); i++) {
		const pci_devfn_t d = PCI_DEV(0, pci_stock[i].dev, pci_stock[i].fn);
		const uint32_t old = pci_s_read_config32(d, pci_stock[i].reg);
		pci_s_write_config32(d, pci_stock[i].reg, pci_stock[i].val);
		printk(BIOS_INFO, "PCI stock 00:%02x.%u+%03x: %08x -> %08x (read %08x)\n",
		       pci_stock[i].dev, pci_stock[i].fn, pci_stock[i].reg, old, pci_stock[i].val,
		       pci_s_read_config32(d, pci_stock[i].reg));
		snprintf(where, sizeof(where), "PCI 00:%02x.%u+%03x", pci_stock[i].dev,
			 pci_stock[i].fn, pci_stock[i].reg);
		vermeer_irq_probe(where);
	}
	vermeer_irq_events("after PCI stock values");
}

BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_EXIT, pci_stock_apply, NULL);
