/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Hide the GPP bridges that have no endpoint, as stock AGESA does.
 *
 * Stock 1.J5 AmdNbioPciePei "Hide Ports" (09e49588 PcieControlPorts, then
 * 09e49609 PcieEnablePorts) sets bits 0 (BridgeDis), 2 (CfgDis) and 18 in
 * IOHC_BRIDGE_CNTL, SMN 0x13b31004 + NBIO * 0x100000 + index * 0x400, for all
 * 18 bridges, then clears bits 0 and 2 again on ports with an endpoint. Under
 * stock Linux 00:01.2, 00:02.1, 00:03.2 and 00:04.1 are therefore absent.
 *
 * coreboot leaves those bridges visible; edk2's PciBus hangs enabling
 * 00:01.2 (2026-11-02 18:02 boot). The stock index-to-bridge table is not
 * decoded, so the mapping is measured: setting only CfgDis on one index makes
 * exactly one bridge read all ones, after which the value is restored.
 */

#include <amdblocks/smn.h>
#include <bootstate.h>
#include <console/console.h>
#include <device/device.h>
#include <device/pci_def.h>
#include <device/pci_ops.h>
#include <soc/pci_windows.h>

#define IOHC_BRIDGE_CNTL(i)	(0x13b31004U + VERMEER_NBIO_SMN_OFFSET + (i) * 0x400U)
#define IOHC_BRIDGE_COUNT	18
#define BRIDGE_DIS		BIT(0)
#define CFG_DIS			BIT(2)
#define BRIDGE_CNTL_BIT18	BIT(18)

static bool is_gpp_bridge(pci_devfn_t dev)
{
	const uint32_t id = pci_s_read_config32(dev, PCI_VENDOR_ID);
	return id == 0x14831022 || id == 0x14841022;
}

/* Return the bus-0 devfn that disappears when only CfgDis is set on index i. */
static int measure_bridge(unsigned int i)
{
	const uint32_t reg = IOHC_BRIDGE_CNTL(i);
	const uint32_t saved = smn_read32(reg);
	bool present[0x100];
	int found = -1;

	if (saved == 0xffffffff || (saved & CFG_DIS))
		return -1;
	for (unsigned int devfn = 0; devfn < 0x100; devfn++)
		present[devfn] = is_gpp_bridge(PCI_DEV(0, PCI_SLOT(devfn), PCI_FUNC(devfn)));
	smn_write32(reg, saved | CFG_DIS);
	for (unsigned int devfn = 0; devfn < 0x100; devfn++) {
		if (!present[devfn])
			continue;
		if (pci_s_read_config32(PCI_DEV(0, PCI_SLOT(devfn), PCI_FUNC(devfn)),
					PCI_VENDOR_ID) == 0xffffffff) {
			found = found == -1 ? (int)devfn : -2;
		}
	}
	smn_write32(reg, saved);
	return found;
}

static void vermeer_hide_unused_bridges(void *unused)
{
	for (unsigned int i = 0; i < IOHC_BRIDGE_COUNT; i++) {
		const uint32_t reg = IOHC_BRIDGE_CNTL(i);
		const uint32_t before = smn_read32(reg);
		const int devfn = measure_bridge(i);

		if (devfn < 0) {
			printk(BIOS_INFO, "Vermeer bridge hide: index %2u cntl %08x -> %s\n", i,
			       before, devfn == -2 ? "several bridges vanished, skipped" :
			       "no visible bridge");
			continue;
		}

		const struct device *dev = pcidev_path_on_root(devfn);
		const bool used = dev && dev->enabled;
		printk(BIOS_INFO, "Vermeer bridge hide: index %2u cntl %08x -> 00:%02x.%x %s\n",
		       i, before, PCI_SLOT(devfn), PCI_FUNC(devfn),
		       used ? "in use, kept" : "unused, hiding");
		if (used)
			continue;

		smn_write32(reg, before | BRIDGE_DIS | CFG_DIS | BRIDGE_CNTL_BIT18);
		printk(BIOS_INFO, "Vermeer bridge hide:   cntl %08x, vendor now %08x\n",
		       smn_read32(reg),
		       pci_s_read_config32(PCI_DEV(0, PCI_SLOT(devfn), PCI_FUNC(devfn)),
					   PCI_VENDOR_ID));
	}
}

/* After coreboot has finished with the bridges, before the payload scans them. */
BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_ENTRY, vermeer_hide_unused_bridges, NULL);
