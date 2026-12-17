/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef MS7B86_EZDEBUG_H
#define MS7B86_EZDEBUG_H

/* EZ Debug LEDs, can be combined; EZ_CPU is dropped when EZ_DRAM is set. */
#define EZ_CPU		(1 << 0)
#define EZ_DRAM		(1 << 1)
#define EZ_VGA		(1 << 2)
#define EZ_BOOT		(1 << 3)

/*
 * Progress codes shown by coreboot. Before these, the bootblock's first assembly
 * instructions show DRAM + BOOT (see include/mainboard/noncar.inc).
 */
#define EZ_STAGE_BOOTBLOCK	EZ_DRAM			/* bootblock C code runs */
#define EZ_STAGE_FCH		(EZ_DRAM | EZ_VGA)	/* FCH early init done */
#define EZ_STAGE_CONSOLE	EZ_VGA			/* serial console set up */
#define EZ_STAGE_ROMSTAGE	EZ_BOOT			/* romstage, CBMEM created */
#define EZ_STAGE_RAMSTAGE	(EZ_DRAM | EZ_VGA | EZ_BOOT)	/* ramstage started */
#define EZ_STAGE_DONE		0			/* ramstage finished */

void ez_debug_leds(unsigned int leds);
void ms7b86_print_previous_post_codes(void);

#endif
