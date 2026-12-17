/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * AMD extended APIC: when Extended APIC Control (0x410) bit 0 IerEn is set,
 * a vector is only delivered if its bit in the Interrupt Enable Registers
 * (0x480 + 0x10 * (vector / 32)) is set; otherwise it stays pending in IRR.
 *
 * edk2's LAPIC timer on this board (2026-11-02 18:30 boot) showed exactly that:
 * SVR 0x10f, TPR/PPR 0, EFLAGS.IF 1, counter running, vector 32 pending in IRR,
 * ISR empty, zero ticks. Log the extended registers and clear IerEn on the BSP
 * before the payload runs.
 */

#include <bootstate.h>
#include <console/console.h>
#include <arch/io.h>
#include <cpu/x86/lapic.h>

#define EXT_APIC_FEATURE	0x400
#define EXT_APIC_CTRL		0x410
#define EXT_APIC_IER(n)		(0x480 + 0x10 * (n))
#define EXT_APIC_CTRL_IER_EN	(1 << 0)
#define EXT_APIC_FEATURE_IER	(1 << 0)

static void vermeer_apic_ext_fixup(void *unused)
{
	const uint32_t feature = lapic_read(EXT_APIC_FEATURE);
	const uint32_t ctrl = lapic_read(EXT_APIC_CTRL);

	printk(BIOS_INFO, "Vermeer APIC: id %x svr %x tpr %x ext-feature %08x ext-ctrl %08x\n",
	       lapicid(), lapic_read(LAPIC_SPIV), lapic_read(LAPIC_TASKPRI), feature, ctrl);
	printk(BIOS_INFO, "Vermeer APIC: lvt timer %x lint0 %x lint1 %x err %x isr1 %x irr1 %x\n",
	       lapic_read(0x320), lapic_read(0x350), lapic_read(0x360), lapic_read(0x370),
	       lapic_read(0x110), lapic_read(0x210));
	outb(0x0a, 0x20);
	const uint8_t irr_m = inb(0x20);
	outb(0x0a, 0xa0);
	const uint8_t irr_s = inb(0xa0);
	printk(BIOS_INFO, "Vermeer APIC: PIC imr %02x %02x irr %02x %02x\n",
	       inb(0x21), inb(0xa1), irr_m, irr_s);
	if (!(feature & EXT_APIC_FEATURE_IER))
		return;
	printk(BIOS_INFO, "Vermeer APIC: IER %08x %08x %08x %08x %08x %08x %08x %08x\n",
	       lapic_read(EXT_APIC_IER(0)), lapic_read(EXT_APIC_IER(1)),
	       lapic_read(EXT_APIC_IER(2)), lapic_read(EXT_APIC_IER(3)),
	       lapic_read(EXT_APIC_IER(4)), lapic_read(EXT_APIC_IER(5)),
	       lapic_read(EXT_APIC_IER(6)), lapic_read(EXT_APIC_IER(7)));
	if (ctrl & EXT_APIC_CTRL_IER_EN) {
		lapic_write(EXT_APIC_CTRL, ctrl & ~EXT_APIC_CTRL_IER_EN);
		printk(BIOS_INFO, "Vermeer APIC: IerEn was set, cleared; ext-ctrl now %08x\n",
		       lapic_read(EXT_APIC_CTRL));
	}
}

BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_ENTRY, vermeer_apic_ext_fixup, NULL);
