/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * B450 (Promontory) xHCI firmware upload.
 *
 * The chipset xHCI reports port changes from hardware, but its command ring
 * is serviced by controller firmware that the host firmware has to upload on
 * every cold boot. Without it Enable Slot never completes. The firmware sits
 * at the flash offset named by the EFS lp_promontory_fw_ptr (0xff000000, i.e.
 * flash offset 0 on this board): "_PT_", length, byte checksum over
 * [0xc, length), then 0x1c000 bytes of code.
 *
 * Sequence reproduced from stock 1.J5 FchPromontoryXhciPei 09dcc4ac (the
 * variant stock uses for 1022:43d5): an indirect register window at BAR+0x3000
 * (address low/high at +0/+1, data at +4, busy at +9 bit 7), upload mode at
 * config 0xef, auto-incrementing word address at config 0xe2, data at
 * BAR+0x3010. Config 0xf0 reads 0x55aa55aa once firmware is running.
 * Stock's unbounded waits are bounded here.
 */

#include <commonlib/bsd/helpers.h>
#include <console/console.h>
#include <delay.h>
#include <device/device.h>
#include <device/mmio.h>
#include <device/pci.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <timer.h>
#include <types.h>

#define PT_FW_FLASH		((const uint8_t *)0xff000000)
#define PT_FW_HDR		0xc
#define PT_FW_SIZE		0x1c000
#define PT_FW_SIG		0x5f54505f	/* "_PT_" */

#define PT_CFG_ADDR		0xe2
#define PT_CFG_UPLOAD		0xef
#define PT_CFG_FW_RUNNING	0xf0
#define PT_FW_RUNNING		0x55aa55aa

#define PT_WIN_ADDR_LO		0x3000
#define PT_WIN_ADDR_HI		0x3001
#define PT_WIN_DATA		0x3004
#define PT_WIN_STATUS		0x3009
#define PT_FW_DATA		0x3010

#define XHCI_USBCMD		0x20	/* CAPLENGTH is 0x20 on this controller */
#define XHCI_USBCMD_HCRST	BIT(1)

#define PT_TIMEOUT_US		100000

static bool wait_byte(uintptr_t addr, uint8_t value, bool equal)
{
	struct stopwatch sw;
	stopwatch_init_usecs_expire(&sw, PT_TIMEOUT_US);
	while ((read8p(addr) == value) != equal) {
		if (stopwatch_expired(&sw))
			return false;
	}
	return true;
}

static bool window_idle(uintptr_t mmio)
{
	struct stopwatch sw;
	stopwatch_init_usecs_expire(&sw, PT_TIMEOUT_US);
	while (read8p(mmio + PT_WIN_STATUS) & 0x80) {
		if (stopwatch_expired(&sw))
			return false;
	}
	return true;
}

/* Stock 09dcc159: each byte is read back before the next one is written. */
static bool window_write(uintptr_t mmio, uint16_t addr, uint8_t value)
{
	write8p(mmio + PT_WIN_ADDR_LO, addr & 0xff);
	if (!wait_byte(mmio + PT_WIN_ADDR_LO, addr & 0xff, true) || !window_idle(mmio))
		return false;
	write8p(mmio + PT_WIN_ADDR_HI, addr >> 8);
	if (!wait_byte(mmio + PT_WIN_ADDR_HI, addr >> 8, true) || !window_idle(mmio))
		return false;
	write8p(mmio + PT_WIN_DATA, value);
	return wait_byte(mmio + PT_WIN_DATA, value, true) && window_idle(mmio);
}

/* Stock 09dcc1d6 (address hard-coded to 0x5040 there). */
static int window_read(uintptr_t mmio, uint16_t addr)
{
	write8p(mmio + PT_WIN_ADDR_LO, addr & 0xff);
	if (!wait_byte(mmio + PT_WIN_ADDR_LO, addr & 0xff, true) || !window_idle(mmio))
		return -1;
	write8p(mmio + PT_WIN_ADDR_HI, addr >> 8);
	if (!wait_byte(mmio + PT_WIN_ADDR_HI, addr >> 8, true) || !window_idle(mmio))
		return -1;
	return read8p(mmio + PT_WIN_DATA);
}

static bool wait_hcrst_clear(uintptr_t mmio)
{
	struct stopwatch sw;
	stopwatch_init_msecs_expire(&sw, 1000);
	while (read32p(mmio + XHCI_USBCMD) & XHCI_USBCMD_HCRST) {
		if (stopwatch_expired(&sw))
			return false;
		udelay(100);
	}
	return true;
}

static bool set_address(struct device *dev, uint16_t addr)
{
	struct stopwatch sw;
	pci_write_config16(dev, PT_CFG_ADDR, addr);
	stopwatch_init_usecs_expire(&sw, PT_TIMEOUT_US);
	while (pci_read_config16(dev, PT_CFG_ADDR) != addr) {
		if (stopwatch_expired(&sw))
			return false;
	}
	return true;
}

/* Each data write advances config 0xe2 by 2; wait for that before the next. */
static bool push_dword(struct device *dev, uintptr_t mmio, uint16_t addr, uint32_t data)
{
	struct stopwatch sw;
	write32p(mmio + PT_FW_DATA, data);
	stopwatch_init_usecs_expire(&sw, PT_TIMEOUT_US);
	while (pci_read_config16(dev, PT_CFG_ADDR) == addr) {
		if (stopwatch_expired(&sw))
			return false;
	}
	return true;
}

static const uint8_t *find_firmware(void)
{
	const uint8_t *fw = PT_FW_FLASH;
	const uint32_t sig = read32(fw);
	const uint32_t len = read32(fw + 4);
	const uint32_t sum = read32(fw + 8);
	if (sig != PT_FW_SIG || len != PT_FW_HDR + PT_FW_SIZE) {
		printk(BIOS_ERR, "Promontory xHCI: no firmware at flash 0 (sig %08x len %x)\n",
		       sig, len);
		return NULL;
	}
	uint32_t calc = 0;
	for (uint32_t i = PT_FW_HDR; i < len; i++)
		calc += fw[i];
	if (calc != sum) {
		printk(BIOS_ERR, "Promontory xHCI: firmware checksum %08x, header %08x\n",
		       calc, sum);
		return NULL;
	}
	printk(BIOS_INFO, "Promontory xHCI: firmware %02x%02x%02x%02x%02x%02x, %u bytes\n",
	       fw[PT_FW_HDR + 0x80], fw[PT_FW_HDR + 0x81], fw[PT_FW_HDR + 0x82],
	       fw[PT_FW_HDR + 0x83], fw[PT_FW_HDR + 0x84], fw[PT_FW_HDR + 0x85],
	       PT_FW_SIZE);
	return fw + PT_FW_HDR;
}

static const char *upload_firmware(struct device *dev, uintptr_t mmio, const uint8_t *fw)
{
	if (!window_write(mmio, 0x5040, 2) || !window_write(mmio, 0x5042, 1))
		return "window setup";
	if (!wait_hcrst_clear(mmio))
		return "reset before upload";
	if (!window_write(mmio, 0x500e, 1))
		return "window 500e";
	pci_write_config8(dev, PT_CFG_UPLOAD, 0x80);

	/* First 64 KiB: two 32 KiB banks interleaved per 16-bit word. */
	if (!set_address(dev, 0))
		return "address 0";
	for (uint32_t i = 0; i < 0x8000; i += 2) {
		const uint32_t data = fw[i] | fw[i + 1] << 8 |
				      fw[0x8000 + i] << 16 | (uint32_t)fw[0x8001 + i] << 24;
		if (!push_dword(dev, mmio, i, data))
			return "bank 0 data";
	}

	/* Next 48 KiB: 32 KiB low halves, 16 KiB high halves for the first part. */
	if (!set_address(dev, 0x8000))
		return "address 8000";
	for (uint32_t k = 0; k < 0x4000; k++) {
		const uint32_t j = 2 * k;
		uint32_t data = fw[0x10000 + j] | fw[0x10001 + j] << 8;
		if (k < 0x2000)
			data |= fw[0x18000 + j] << 16 | (uint32_t)fw[0x18001 + j] << 24;
		if (!push_dword(dev, mmio, 0x8000 + j, data))
			return "bank 1 data";
	}

	int state = -1;
	for (int tries = 0; tries < 1000 && state != 3; tries++) {
		if (!window_write(mmio, 0x5040, 3))
			return "window start";
		state = window_read(mmio, 0x5040);
	}
	if (state != 3)
		return "start handshake";
	pci_write_config8(dev, PT_CFG_UPLOAD, 0);
	if (!window_write(mmio, 0x500e, 0))
		return "window 500e clear";
	if (!wait_hcrst_clear(mmio))
		return "reset after upload";
	return NULL;
}

static void promontory_xhci_init(struct device *dev)
{
	const uint32_t running = pci_read_config32(dev, PT_CFG_FW_RUNNING);
	if (running == PT_FW_RUNNING) {
		printk(BIOS_INFO, "Promontory xHCI: %s firmware already running\n",
		       dev_path(dev));
		return;
	}
	const struct resource *res = probe_resource(dev, PCI_BASE_ADDRESS_0);
	if (!res || !res->base) {
		printk(BIOS_ERR, "Promontory xHCI: %s has no BAR0\n", dev_path(dev));
		return;
	}
	const uint8_t *fw = find_firmware();
	if (!fw)
		return;

	const uintptr_t mmio = (uintptr_t)res->base;
	pci_or_config16(dev, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
	printk(BIOS_INFO, "Promontory xHCI: %s uploading (BAR0 %lx, 0xf0 %08x)\n",
	       dev_path(dev), (unsigned long)mmio, running);

	struct stopwatch sw;
	stopwatch_init(&sw);
	const char *failed = upload_firmware(dev, mmio, fw);
	if (failed) {
		pci_write_config8(dev, PT_CFG_UPLOAD, 0);
		printk(BIOS_ERR, "Promontory xHCI: upload failed at %s after %lld us\n",
		       failed, stopwatch_duration_usecs(&sw));
		return;
	}
	printk(BIOS_INFO, "Promontory xHCI: upload done in %lld us, 0xf0 %08x, USBCMD %08x\n",
	       stopwatch_duration_usecs(&sw), pci_read_config32(dev, PT_CFG_FW_RUNNING),
	       read32p(mmio + XHCI_USBCMD));
}

static struct device_operations promontory_xhci_ops = {
	.read_resources		= pci_dev_read_resources,
	.set_resources		= pci_dev_set_resources,
	.enable_resources	= pci_dev_enable_resources,
	.init			= promontory_xhci_init,
	.ops_pci		= &pci_dev_ops_pci,
};

static const unsigned short promontory_xhci_ids[] = {
	0x43d5,	/* B450 */
	0
};

static const struct pci_driver promontory_xhci __pci_driver = {
	.ops		= &promontory_xhci_ops,
	.vendor		= PCI_VID_AMD,
	.devices	= promontory_xhci_ids,
};
