/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * What stock 1.J5 does at ReadyToBoot / ExitBootServices (emulated with an OS
 * loader stand-in, tools/emuc EMU_EBS, 2026-11-04), replayed before the payload
 * with an interrupt probe after each step:
 *
 *   1. PSP mailbox command 0x06 (BootDone). coreboot's own psp_notify_boot_done()
 *      fails here ("No usable PSP MMIO found"), so the PSP never got it. Sent via
 *      the SMN mailbox (0x03810570/74/78) as stock PEI talks to the PSP.
 *   2. FchHuashanDxe IRQ router APIC-mode table (0xC00/0xC01).
 *   3. FchHuashanDxe PMxBE = 0, PMx0B = 2; AmdFabricDxe D18F4x44 = 0.
 */

#include <amdblocks/acpimmio.h>
#include <amdblocks/smn.h>
#include <arch/cache.h>
#include <arch/io.h>
#include <bootstate.h>
#include <console/console.h>
#include <delay.h>
#include <device/pci_ops.h>
#include <soc/irq_probe.h>
#include <timer.h>
#include <types.h>

#define PSP_SMN_CMD	0x03810570
#define PSP_SMN_BUF_LO	0x03810574
#define PSP_SMN_BUF_HI	0x03810578
#define PSP_READY	BIT(31)
#define PSP_CMD_MASK	0x00ff0000
#define MBOX_BOOT_DONE	0x06

static volatile uint32_t mbox_buf[8] __aligned(64) = { 8, 0 };	/* TotalSize, Status */

static bool psp_wait(uint32_t *v, unsigned int ms)
{
	struct stopwatch sw;
	stopwatch_init_msecs_expire(&sw, ms);
	do {
		*v = smn_read32(PSP_SMN_CMD);
		if ((*v & PSP_READY) && !(*v & PSP_CMD_MASK))
			return true;
		udelay(100);
	} while (!stopwatch_expired(&sw));
	return false;
}

static void psp_boot_done(void)
{
	uint32_t v;
	if (!psp_wait(&v, 200)) {
		printk(BIOS_ERR, "Stock handoff: PSP mailbox not ready (%08x), BootDone skipped\n", v);
		return;
	}
	mbox_buf[0] = 8;
	mbox_buf[1] = 0;
	wbinvd();
	smn_write32(PSP_SMN_BUF_HI, 0);
	smn_write32(PSP_SMN_BUF_LO, (uint32_t)(uintptr_t)mbox_buf);
	smn_write32(PSP_SMN_CMD, MBOX_BOOT_DONE << 16);
	const bool ok = psp_wait(&v, 1000);
	printk(BIOS_INFO, "Stock handoff: PSP BootDone %s, mailbox %08x (status %04x), buffer status %08x\n",
	       ok ? "acknowledged" : "TIMED OUT", v, v & 0xffff, mbox_buf[1]);
}

static const struct { uint8_t idx, val; } irq_router_apic[] = {
	{ 0x80, 0x10 }, { 0x81, 0x11 }, { 0x82, 0x12 }, { 0x83, 0x13 },
	{ 0x97, 0x10 }, { 0x9a, 0x10 }, { 0xc3, 0x05 }, { 0xe2, 0x07 },
	{ 0xf4, 0x03 }, { 0xf5, 0x04 }, { 0xf8, 0x03 }, { 0xf9, 0x04 },
	{ 0xf0, 0x04 }, { 0xf1, 0x0b }, { 0xf2, 0x0a }, { 0xf3, 0x06 },
	{ 0xf6, 0x0e }, { 0xf7, 0x0f },
};

static void stock_handoff(void *unused)
{
	vermeer_irq_probe("handoff: before");

	psp_boot_done();
	vermeer_irq_probe("handoff: after PSP BootDone");
	vermeer_irq_events("after PSP BootDone");

	for (size_t i = 0; i < ARRAY_SIZE(irq_router_apic); i++) {
		outb(irq_router_apic[i].idx, 0xc00);
		outb(irq_router_apic[i].val, 0xc01);
	}
	vermeer_irq_probe("handoff: after IRQ router APIC table");

	pm_write8(0xbe, 0);
	pm_write8(0x0b, 2);
	pci_s_write_config32(PCI_DEV(0, 0x18, 4), 0x44, 0);
	vermeer_irq_probe("handoff: after PMxBE/PMx0B/D18F4x44");
	vermeer_irq_events("after stock handoff");
}

BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_BOOT, BS_ON_ENTRY, stock_handoff, NULL);
