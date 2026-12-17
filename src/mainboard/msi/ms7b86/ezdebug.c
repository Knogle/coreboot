/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/io.h>
#include <gpio.h>

#include "ezdebug.h"

/*
 * EZ Debug LEDs, schematic r1.0 p.58. All four are driven by APU GPIOs:
 *   CPU  (GPIO97): on when GPIO97 is high and GPIO98 is high (VQ23 in series with VQ26)
 *   DRAM (GPIO98): on when low
 *   VGA  (GPIO99): on when low
 *   BOOT (GPIO100): on when low
 * After reset GPIO97 is an input pulled high and the others default high, so only the
 * CPU LED is lit until firmware changes them. The IOMUX is left as the vendor default.
 */
#define GPIO_EZ_CPU	97
#define GPIO_EZ_DRAM	98
#define GPIO_EZ_VGA	99
#define GPIO_EZ_BOOT	100

void ez_debug_leds(unsigned int leds)
{
	gpio_output(GPIO_EZ_DRAM, !(leds & EZ_DRAM));
	gpio_output(GPIO_EZ_VGA, !(leds & EZ_VGA));
	gpio_output(GPIO_EZ_BOOT, !(leds & EZ_BOOT));
	gpio_output(GPIO_EZ_CPU, !!(leds & EZ_CPU));

	if (CONFIG(MS7B86_EZDEBUG_HOLD)) {
		/* ~3 s; port 0x80 writes take about 1 us and need no timer setup */
		for (unsigned int i = 0; i < 3000000; i++)
			outb(0, 0x80);
	}
}
