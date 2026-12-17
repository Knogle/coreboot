/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * The CPU's own xHCI (0b:00.3, 1022:149c) is owned by the SMU on Matisse/Vermeer.
 * Until the host asks the SMU to bring it up, its MMIO reads all ones. Stock
 * 1.J5 FchHuashanPei (FchHSXhciInitBootProgram, 09dc7ea7) first sends optional
 * board tuning through UsbConfigUpdate (0x13), then {0, 0, 0, 0xc0000001}
 * through 0x13, then message 0x0a. Only those last two are sent here; the
 * port-disable / over-current / PHY tuning messages keep their reset defaults.
 */

#include <amdblocks/smu.h>
#include <bootstate.h>
#include <console/console.h>
#include <device/device.h>
#include <device/mmio.h>
#include <device/pci.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <soc/smu.h>

static void vermeer_usb_smu_init(void *unused)
{
	struct smu_payload msg = { .msg = { 0, 0, 0, 0xc0000001 } };
	int32_t resp = send_smu_message_raw(SMC_MSG_USB_CONFIG_UPDATE, &msg);
	printk(BIOS_INFO, "Vermeer USB: SMU UsbConfigUpdate commit resp %x out %08x %08x\n",
	       resp, msg.msg[0], msg.msg[1]);

	struct smu_payload init = { 0 };
	resp = send_smu_message_raw(SMC_MSG_USB_INIT, &init);
	printk(BIOS_INFO, "Vermeer USB: SMU message 0x0a resp %x out %08x %08x\n",
	       resp, init.msg[0], init.msg[1]);
}

BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_EXIT, vermeer_usb_smu_init, NULL);

/* Report whether the controller came up: HCIVERSION/CAPLENGTH at BAR0. */
static void vermeer_xhci_init(struct device *dev)
{
	const struct resource *res = probe_resource(dev, PCI_BASE_ADDRESS_0);
	if (!res || !res->base) {
		printk(BIOS_ERR, "Vermeer USB: %s has no BAR0\n", dev_path(dev));
		return;
	}
	pci_or_config16(dev, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
	const uintptr_t mmio = (uintptr_t)res->base;
	printk(BIOS_INFO, "Vermeer USB: %s BAR0 %lx cap %08x hcs1 %08x\n", dev_path(dev),
	       (unsigned long)mmio, read32p(mmio), read32p(mmio + 4));
}

static struct device_operations vermeer_xhci_ops = {
	.read_resources		= pci_dev_read_resources,
	.set_resources		= pci_dev_set_resources,
	.enable_resources	= pci_dev_enable_resources,
	.init			= vermeer_xhci_init,
	.ops_pci		= &pci_dev_ops_pci,
};

static const struct pci_driver vermeer_xhci __pci_driver = {
	.ops	= &vermeer_xhci_ops,
	.vendor	= PCI_VID_AMD,
	.device	= 0x149c,
};
