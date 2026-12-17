/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Legacy interrupt path experiment (2026-11-04). The ExtINT probe shows the 8259
 * IRR stays 0 with the PIT running, i.e. IRQ0 never reaches the PIC. Stock DXE
 * (recorded with tools/emuc) programs, for the PIT -> 8259 -> LINT0 path:
 *   SbDxe:              PMx00 low byte 0x77/0xf7 (bit 2 set), LPC 00:14.3+7c = 0xa07,
 *                       PIT ch0 mode 3, FCH IOAPIC ID
 *   AmiLegacyInterrupt: IRQ router 0x80..0x87 = 0x1f
 *   FchHuashanDxe:      IRQ router 0x08 = 0xf9
 *   state diff (Linux): PMx47 0x88, PMx54 0x90
 * Dump everything relevant (PIT counting, HPET legacy replacement, IRQ router, SMI
 * status), apply the stock values, dump again. The ExtINT probes (C/E) follow.
 */

#include <amdblocks/acpimmio.h>
#include <arch/io.h>
#include <bootstate.h>
#include <console/console.h>
#include <device/mmio.h>
#include <device/pci_ops.h>
#include <delay.h>
#include <soc/irq_probe.h>

#define LPC_DEV		PCI_DEV(0, 0x14, 3)
#define HPET_BASE	0xfed00000

static uint8_t irq_router(uint8_t idx)
{
	outb(idx, 0xc00);
	return inb(0xc01);
}

static uint16_t pit_ch0_count(void)
{
	outb(0x00, 0x43);                 /* latch counter 0 */
	const uint8_t lo = inb(0x40);
	return lo | inb(0x40) << 8;
}

static void dump(const char *when)
{
	printk(BIOS_INFO, "FCH irq %s: PMx00 %08x PMx44 %08x PMx47 %02x PMx54 %02x PMx08 %08x\n", when,
	       pm_read32(0x00), pm_read32(0x44), pm_read8(0x47), pm_read8(0x54), pm_read32(0x08));
	printk(BIOS_INFO, "FCH irq %s: LPC 44 %08x 48 %08x 7c %08x\n", when,
	       pci_s_read_config32(LPC_DEV, 0x44), pci_s_read_config32(LPC_DEV, 0x48),
	       pci_s_read_config32(LPC_DEV, 0x7c));
	printk(BIOS_INFO, "FCH irq %s: HPET cap %08x cfg %08x (enable %u legacy-route %u) t0 cfg %08x\n", when,
	       read32p(HPET_BASE), read32p(HPET_BASE + 0x10), read32p(HPET_BASE + 0x10) & 1,
	       (read32p(HPET_BASE + 0x10) >> 1) & 1, read32p(HPET_BASE + 0x100));
	printk(BIOS_INFO, "FCH irq %s: irq router", when);
	for (unsigned int i = 0; i < 0x18; i++)
		printk(BIOS_INFO, " %02x", irq_router(i));
	printk(BIOS_INFO, " | 80+:");
	for (unsigned int i = 0x80; i < 0x98; i++)
		printk(BIOS_INFO, " %02x", irq_router(i));
	printk(BIOS_INFO, "\n");
	printk(BIOS_INFO, "FCH irq %s: SMI status 80 %08x 84 %08x 88 %08x 8c %08x 90 %08x, 10 %08x 14 %08x, PM1 sts %04x en %04x\n",
	       when, smi_read32(0x80), smi_read32(0x84), smi_read32(0x88), smi_read32(0x8c), smi_read32(0x90),
	       smi_read32(0x10), smi_read32(0x14), inw(0x800), inw(0x802));
	/* Is the PIT counting? Program ch0 mode 2 and sample. */
	outb(0x34, 0x43);
	outb(0x00, 0x40);
	outb(0x00, 0x40);
	const uint16_t c1 = pit_ch0_count();
	udelay(1000);
	const uint16_t c2 = pit_ch0_count();
	printk(BIOS_INFO, "FCH irq %s: PIT ch0 %04x -> %04x after 1 ms (%s), port61 %02x\n", when, c1, c2,
	       c1 != c2 ? "counting" : "STUCK", inb(0x61));
}

static void fch_irq_stock(void *unused)
{
	dump("before");

	/* HPET legacy replacement would steal IRQ0 from the 8259 */
	const uint32_t hcfg = read32p(HPET_BASE + 0x10);
	if (hcfg & 2)
		write32p(HPET_BASE + 0x10, hcfg & ~2u);

	pm_write8(0x00, pm_read8(0x00) | BIT(2));
	pm_write8(0x47, 0x88);
	pm_write8(0x54, 0x90);
	pci_s_write_config32(LPC_DEV, 0x7c, 0xa07);
	outb(0x08, 0xc00);
	outb(0xf9, 0xc01);
	/* stock PEI FchHuashanPei: index 0x09 = 0x99 (ours e7); SEC: LPC 0x44 = 0x2003c041 */
	/* PIRQ_MISC0 (PIC bank index 0x09): masked OR of bit 4 only, keeping the other
	   bits (e7 -> f7), as in the ASRock AM4 bring-up that fixed this exact timer
	   panic (2026-10-18). The earlier write of 0x99 also cleared bits 1, 2, 5, 6. */
	outb(0x09, 0xc00);
	const uint8_t misc0 = inb(0xc01);
	outb(0x09, 0xc00);
	outb(misc0 | BIT(4), 0xc01);
	outb(0x09, 0xc00);
	printk(BIOS_INFO, "FCH irq: PIRQ_MISC0 %02x -> %02x\n", misc0, inb(0xc01));
	pci_s_write_config32(LPC_DEV, 0x44, pci_s_read_config32(LPC_DEV, 0x44) | 0x2003c001);
	for (unsigned int i = 0x80; i < 0x88; i++) {
		outb(i, 0xc00);
		outb(0x1f, 0xc01);
	}
	/* IRQ0 (PIT) to the 8259 in the PIC-side table, as stock leaves index 0 */
	dump("after");
	vermeer_irq_probe("after FCH stock irq setup");
}

BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, fch_irq_stock, NULL);
