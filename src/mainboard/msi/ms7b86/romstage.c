/* SPDX-License-Identifier: GPL-2.0-only */

#include <cbmem.h>
#include <console/console.h>
#include <soc/irq_probe.h>

#include "ezdebug.h"

static void show_romstage(int is_recovery)
{
	post_code(0xd1);
	ez_debug_leds(EZ_STAGE_ROMSTAGE);
	vermeer_irq_probe("romstage");
}
CBMEM_CREATION_HOOK(show_romstage);
