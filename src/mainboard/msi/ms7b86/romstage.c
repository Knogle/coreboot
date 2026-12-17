/* SPDX-License-Identifier: GPL-2.0-only */

#include <cbmem.h>
#include <commonlib/helpers.h>
#include <console/console.h>
#include <cpu/amd/mtrr.h>
#include <halt.h>
#include <soc/irq_probe.h>

#include "ezdebug.h"

#if CONFIG(MS7C02_SERIAL_UPDATE)
#define MS7C02_CBMEM_TOP 0x02800000

uintptr_t cbmem_top_chipset(void)
{
	uintptr_t usable_top = get_top_of_mem_below_4gb();

	if (CONFIG_SMM_TSEG_SIZE)
		usable_top = ALIGN_DOWN(usable_top - CONFIG_SMM_TSEG_SIZE,
					CONFIG_SMM_TSEG_SIZE);
	if (usable_top < MS7C02_CBMEM_TOP)
		die("MS7B86: low CBMEM arena is outside usable DRAM\n");

	return MS7C02_CBMEM_TOP;
}

#endif

static void show_romstage(int is_recovery)
{
	post_code(0xd1);
	ez_debug_leds(EZ_STAGE_ROMSTAGE);
	vermeer_irq_probe("romstage");
}
CBMEM_CREATION_HOOK(show_romstage);
