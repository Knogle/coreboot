/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/smn.h>
#include <bootstate.h>
#include <console/console.h>
#include <device/device.h>
#include <device/mmio.h>
#include <device/pci.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <soc/nbif.h>

#define NBIF_SATA1_CTRL		0x10836008
#define NBIF_MSI_MMC		(7 << 24)
#define SATA1_BAR5		0x10850024
#define SATA1_AHCI		0x03201000
#define SATA1_MISC		(SATA1_AHCI + 0x800)
#define SATA_WRITE_ENABLE	BIT(0)
#define AHCI_CAP_NP		0x1f
#define AHCI_PI			0x0c
#define M2_PORT			4

/* H.40 exposes port 4 behind 00:08.3. The secondary bus number can change. */
static void configure_m2_sata(void *unused)
{
	const struct device *bridge = pcidev_on_root(8, 3);

	if (!bridge || !bridge->enabled || !bridge->downstream)
		return;

	struct device *dev = pcidev_path_behind(bridge->downstream, PCI_DEVFN(0, 0));

	if (!dev || !dev->enabled || dev->vendor != PCI_VID_AMD ||
	    dev->device != PCI_DID_AMD_FAM17H_SATA_AHCI_VER0)
		return;

	struct resource *abar = probe_resource(dev, PCI_BASE_ADDRESS_5);

	if (!abar || !(abar->flags & IORESOURCE_ASSIGNED) || !abar->base ||
	    abar->size < AHCI_PI + sizeof(u32) ||
	    !(pci_read_config16(dev, PCI_COMMAND) & PCI_COMMAND_MEMORY)) {
		printk(BIOS_WARNING, "M.2 SATA: AHCI BAR unavailable on %s\n", dev_path(dev));
		return;
	}

	if ((smn_read32(SATA1_BAR5) & ~PCI_BASE_ADDRESS_MEM_ATTR_MASK) != abar->base) {
		printk(BIOS_WARNING, "M.2 SATA: unexpected BAR on %s\n", dev_path(dev));
		return;
	}

	/*
	 * Vermeer signals vector zero even for port 4 on this board.
	 * Advertise a single shared MSI so the driver checks the global IS.
	 */
	smn_clrsetbits32(NBIF_IRQ_ENABLE, 0, NBIF_SATA1_IRQ);
	smn_clrsetbits32(NBIF_SATA1_CTRL, NBIF_MSI_MMC, 0);

	/* H.40 FchHuashanDxe gates writes to PI and CAP.NP through SATA_MISC. */
	u32 misc = smn_read32(SATA1_MISC);
	smn_write32(SATA1_MISC, misc | SATA_WRITE_ENABLE);
	smn_write32(SATA1_AHCI + AHCI_PI, BIT(M2_PORT));
	smn_clrsetbits32(SATA1_AHCI, AHCI_CAP_NP, 0);
	smn_write32(SATA1_MISC, misc);

	u32 ports = read32(res2mmio(abar, AHCI_PI, 0));
	printk(BIOS_NOTICE, "M.2 SATA: %s PI=%08x IRQ=%08x CTRL=%08x\n",
	       dev_path(dev), ports, smn_read32(NBIF_IRQ_ENABLE),
	       smn_read32(NBIF_SATA1_CTRL));
}

BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_EXIT, configure_m2_sata, NULL);
