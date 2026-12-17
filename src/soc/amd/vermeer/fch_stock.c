/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Write the stock 1.J5 value into every FCH ACPI-MMIO register (SMI/SCI, PM, misc)
 * that the 2026-11-04 read-back found different, one at a time, with an interrupt
 * probe after each: find whether an FCH setting gates maskable interrupt delivery
 * to the running core. GPIO pads, IOMUX, AOAC power, ACPI I/O bases, SPI and the
 * MISC clock registers are left alone. Table: fch_stock_table.h.
 */

#include <bootstate.h>
#include <console/console.h>
#include <device/mmio.h>
#include <soc/irq_probe.h>
#include <stdio.h>
#include <types.h>

#include "fch_stock_table.h"

static void fch_stock_apply(void *unused)
{
	char where[64];

	for (size_t i = 0; i < ARRAY_SIZE(fch_stock); i++) {
		const uintptr_t a = fch_stock[i].addr;
		uint32_t old, now;
		if (fch_stock[i].size == 4) {
			old = read32p(a); write32p(a, fch_stock[i].val); now = read32p(a);
		} else if (fch_stock[i].size == 2) {
			old = read16p(a); write16p(a, fch_stock[i].val); now = read16p(a);
		} else {
			old = read8p(a); write8p(a, fch_stock[i].val); now = read8p(a);
		}
		printk(BIOS_INFO, "FCH stock [%zu] %08lx/%u: %08x -> %08x (read %08x)\n", i,
		       (unsigned long)a, fch_stock[i].size, old, fch_stock[i].val, now);
		snprintf(where, sizeof(where), "FCH %08lx", (unsigned long)a);
		vermeer_irq_probe(where);
	}
	vermeer_irq_events("after FCH stock values");
}

BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_EXIT, fch_stock_apply, NULL);
