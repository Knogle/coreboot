/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/acpimmio.h>
#include <amdblocks/aoac.h>
#include <amdblocks/smn.h>
#include <bootstate.h>
#include <console/console.h>
#include <device/device.h>
#include <device/pci.h>
#include <device/pci_def.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <soc/aoac_defs.h>
#include <soc/nbif.h>
#include <timer.h>

static void disable_nbif_function(u32 reg, u16 device)
{
	u32 value = smn_read32(reg);

	if ((u16)value == device && (value & NBIF_FUNCTION_ENABLE))
		smn_write32(reg, value & ~NBIF_FUNCTION_ENABLE);
}

static void configure_desktop_io(void *unused)
{
	if (!CONFIG(MS7C02_DESKTOP_IO))
		return;

	/* Match the desktop PCI topology before resources are assigned. */
	disable_nbif_function(NBIF_NTB_ID, 0x148b);
	disable_nbif_function(NBIF_PTDMA0_ID, 0x1498);
	disable_nbif_function(NBIF_PTDMA1_ID, 0x1498);
}

static void disable_sdhc(void *unused)
{
	const pci_devfn_t sd = PCI_DEV(0, 0x14, 6);
	const u32 id = ((u32)PCI_DID_AMD_FAM17H_MODEL18H_SD << 16) | PCI_VID_AMD;

	/* No socket or interrupt route. Power down SD before PCI enumeration. */
	if (pci_s_read_config32(sd, PCI_VENDOR_ID) != id)
		return;

	u8 ctl = aoac_read8(AOAC_DEV_D3_CTL(FCH_AOAC_DEV_SD));

	if (ctl == UINT8_MAX || !(ctl & FCH_AOAC_PWR_ON_DEV))
		return;

	power_off_aoac_device(FCH_AOAC_DEV_SD);
	if (!wait_ms(100, pci_s_read_config32(sd, PCI_VENDOR_ID) == UINT32_MAX))
		printk(BIOS_WARNING, "SD controller still visible after power down\n");
}

/* The controller mirrors its writable SSID at 0x4c into PCI config 0x2c. */
#define HDA_SUBSYSTEM_ID	0x4c
#define MS7C02_HDA_SSID		0xec021462

static void configure_hda(void *unused)
{
	if (!CONFIG(MS7C02_DESKTOP_IO))
		return;

	struct device *dev = dev_find_device(PCI_VID_AMD, PCI_DID_AMD_FAM17H_MODEL70H_HDA,
					     NULL);

	if (!dev || !dev->enabled)
		return;

	/* H.40 enables HDA interrupt delivery before codec discovery. */
	smn_clrsetbits32(NBIF_IRQ_ENABLE, 0, NBIF_HDA_IRQ);
	printk(BIOS_DEBUG, "HDA: NBIF IRQ enable: %08x\n", smn_read32(NBIF_IRQ_ENABLE));
	pci_write_config32(dev, HDA_SUBSYSTEM_ID, MS7C02_HDA_SSID);
}

static void enable_io_irqs(void *unused)
{
	/* MSI is enabled by the OS, but delivery also needs the NBIF gates. */
	smn_clrsetbits32(NBIF_IRQ_ENABLE, 0, NBIF_XHCI_IRQ | NBIF_HDA_IRQ);
	printk(BIOS_DEBUG, "Vermeer NBIF IRQ enable: %08x\n", smn_read32(NBIF_IRQ_ENABLE));
}

BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, configure_desktop_io, NULL);
BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, disable_sdhc, NULL);
BOOT_STATE_INIT_ENTRY(BS_DEV_ENABLE, BS_ON_ENTRY, configure_hda, NULL);
BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_EXIT, enable_io_irqs, NULL);
