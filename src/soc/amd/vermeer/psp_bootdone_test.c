/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Does PSP BootDone make maskable interrupts work? After BootDone the board goes
 * silent (no serial output, 2026-11-04 18:03), so the test logs its progress and
 * results to CMOS bank 2 (0x72/0x73, inside the FCH, not behind LPC) and the next
 * boot prints them and skips the test. coreboot's own BootDone stays skipped.
 *
 *   0xe0 state: 0xa1 = armed/running, 0xd0 = done (do not test again)
 *   0xe1 last step reached: 1 mailbox ok, 2 buffer flushed, 3 command written,
 *        4 after 50 ms, 5 after probe, 6 after event matrix
 *   0xe2 timer hits, 0xe3 self-IPI hits, 0xe4 event kinds taken (after BootDone)
 *   0xe5 mailbox before (bits 31..24)
 */

#include <arch/cache.h>
#include <arch/io.h>
#include <bootstate.h>
#include <console/console.h>
#include <delay.h>
#include <device/mmio.h>
#include <halt.h>
#include <soc/irq_probe.h>
#include <types.h>

#define PSP_MBOX	(0xfd200000 + 0x10570)
#define ST_ARMED	0xa1
#define ST_DONE		0xd0

static volatile uint32_t mbox_buf[8] __aligned(64) = { 8, 0 };

static uint8_t cm_rd(uint8_t i) { outb(i, 0x72); return inb(0x73); }
static void cm_wr(uint8_t i, uint8_t v) { outb(i, 0x72); outb(v, 0x73); }
static void step(uint8_t s) { cm_wr(0xe1, s); }

static void bootdone_report(void *unused)
{
	const uint8_t st = cm_rd(0xe0);
	if (st == ST_ARMED || st == ST_DONE) {
		const uint8_t s = cm_rd(0xe1);
		printk(BIOS_EMERG, "BootDone test RESULT (previous boot): last step %u%s, timer hits %u, "
		       "self-IPI hits %u, event kinds taken %u, mailbox before %02x\n", s,
		       s >= 5 ? "" : " (did not reach the probe)", cm_rd(0xe2), cm_rd(0xe3), cm_rd(0xe4),
		       cm_rd(0xe5));
		printk(BIOS_EMERG, "BootDone test RESULT: %s\n",
		       s < 5 ? "board stopped before the probe finished" :
		       (cm_rd(0xe2) || cm_rd(0xe3) || cm_rd(0xe4)) ? "INTERRUPTS WORK after BootDone" :
		       "still no interrupts after BootDone");
		cm_wr(0xe0, ST_DONE);
	}
}

static void bootdone_test(void *unused)
{
	if (cm_rd(0xe0) == ST_DONE) {
		printk(BIOS_INFO, "BootDone test: already done, skipped (CMOS 0xe0 = d0)\n");
		return;
	}
	const uint32_t before = read32p(PSP_MBOX);
	for (uint8_t i = 0xe1; i <= 0xe5; i++)
		cm_wr(i, 0);
	cm_wr(0xe5, before >> 24);
	cm_wr(0xe0, ST_ARMED);
	printk(BIOS_INFO, "BootDone test: mailbox before %08x; progress goes to CMOS, power-cycle if"
	       " the board stops\n", before);
	if (!(before & BIT(31)) || (before & 0x00ff0000)) {
		printk(BIOS_ERR, "BootDone test: mailbox busy, not sending\n");
		cm_wr(0xe0, ST_DONE);
		return;
	}
	step(1);
	mbox_buf[0] = 8;
	mbox_buf[1] = 0;
	wbinvd();
	step(2);
	write32p(PSP_MBOX + 8, 0);
	write32p(PSP_MBOX + 4, (uint32_t)(uintptr_t)mbox_buf);
	write32p(PSP_MBOX, 0x06 << 16);
	step(3);
	mdelay(50);
	step(4);
	vermeer_irq_probe("BootDone test: 50 ms after BootDone");
	cm_wr(0xe2, MIN(vermeer_irqp_last_timer, 255u));
	cm_wr(0xe3, MIN(vermeer_irqp_last_ipi, 255u));
	step(5);
	vermeer_irq_events("BootDone test");
	cm_wr(0xe4, vermeer_irqp_last_events);
	step(6);
	printk(BIOS_EMERG, "PSP BootDone test done: board stopped on purpose. Power-cycle it.\n");
	halt();
}

BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, bootdone_report, NULL);
BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_BOOT, BS_ON_ENTRY, bootdone_test, NULL);
