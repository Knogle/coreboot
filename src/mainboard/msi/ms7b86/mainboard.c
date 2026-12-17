/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/acpi.h>
#include <amdblocks/memmap.h>
#include <bootstate.h>
#include <amdblocks/amd_pci_util.h>
#include <commonlib/helpers.h>
#include <device/device.h>
#include <device/mmio.h>
#include <console/console.h>
#include <cpu/amd/mtrr.h>
#include <types.h>

#include "ezdebug.h"

#if CONFIG(MS7C02_SERIAL_UPDATE)
uintptr_t mainboard_usable_ram_top(void)
{
	uintptr_t usable_top = get_top_of_mem_below_4gb();

	if (CONFIG_SMM_TSEG_SIZE)
		usable_top = ALIGN_DOWN(usable_top - CONFIG_SMM_TSEG_SIZE,
					CONFIG_SMM_TSEG_SIZE);

	return usable_top;
}

#endif

/*
 * FCH IRQ routing. The FCH's own UARTs and I2C controllers are not used on this
 * board (COM1 comes from the NCT6797D on IRQ 4), so they are not routed.
 */
static const struct fch_irq_routing fch_irq_map[] = {
	{ PIRQ_A,	12,		PIRQ_NC },
	{ PIRQ_B,	14,		PIRQ_NC },
	{ PIRQ_C,	15,		PIRQ_NC },
	{ PIRQ_D,	12,		PIRQ_NC },
	{ PIRQ_E,	14,		PIRQ_NC },
	{ PIRQ_F,	15,		PIRQ_NC },
	{ PIRQ_G,	12,		PIRQ_NC },
	{ PIRQ_H,	14,		PIRQ_NC },

	{ PIRQ_SCI,	ACPI_SCI_IRQ,	ACPI_SCI_IRQ },
	{ PIRQ_SD,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_SDIO,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_SATA,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_EMMC,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_GPIO,	11,		11 },
	{ PIRQ_I2C0,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_I2C1,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_I2C2,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_I2C3,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_UART0,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_UART1,	PIRQ_NC,	PIRQ_NC },

	/* The MISC registers are not interrupt numbers */
	{ PIRQ_MISC,	0xfa,		0x00 },
	{ PIRQ_MISC0,	0x91,		0x00 },
	{ PIRQ_HPET_L,	0x00,		0x00 },
	{ PIRQ_HPET_H,	0x00,		0x00 },
};

const struct fch_irq_routing *mb_get_fch_irq_mapping(size_t *length)
{
	*length = ARRAY_SIZE(fch_irq_map);
	return fch_irq_map;
}

static void ez_ramstage(void *unused)
{
	ez_debug_leds(EZ_STAGE_RAMSTAGE);
}
BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, ez_ramstage, NULL);

static void ez_done(void *unused)
{
	ez_debug_leds(EZ_STAGE_DONE);
	for (unsigned int pin = 97; pin <= 100; pin++)
		printk(BIOS_INFO, "MS7B86 LED GPIO%u control=%08x mux=%02x\n", pin,
		       read32p(0xfed81500 + pin * 4), read8p(0xfed80d00 + pin));
}
BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_ENTRY, ez_done, NULL);
