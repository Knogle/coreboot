/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/lpc.h>
#include <bootblock_common.h>
#include <commonlib/helpers.h>
#include <device/pci_ops.h>
#include <device/pnp_ops.h>
#include <device/mmio.h>
#include <console/console.h>
#include <soc/irq_probe.h>
#include <soc/pci_devs.h>
#include <soc/southbridge.h>
#include <superio/nuvoton/common/nuvoton.h>
#include <superio/nuvoton/nct6796d/nct6796d.h>

#include <option.h>
#include <pc80/mc146818rtc.h>
#if CONFIG(USE_OPTION_TABLE)
#include "option_table.h"
#endif

#include "ezdebug.h"

/* NCT6797D at 0x4e; UART A is JCOM1 */
#define GLOBAL_DEV PNP_DEV(CONFIG_SUPERIO_ADDR_BASE, 0)
#define SERIAL_DEV PNP_DEV(CONFIG_SUPERIO_ADDR_BASE, NCT6796D_SP1)
#define LED_DEV PNP_DEV(CONFIG_SUPERIO_ADDR_BASE, NCT6796D_LED)

/*
 * Global (pin multiplexing) registers as MSI's 1.J5 firmware leaves them, read under
 * Linux (analysis/board-state-1J5.txt). They sit in the Super I/O's standby well, so
 * they survive resets and reflashes but go back to chip defaults when the PSU is
 * switched off; without them the UART A pins on JCOM1 stay silent.
 */
static const struct {
	uint8_t reg;
	uint8_t val;
} sio_global[] = {
	{ 0x1a, 0x70 }, { 0x1b, 0x80 }, { 0x1c, 0x10 }, { 0x1d, 0x00 },
	{ 0x22, 0xff }, { 0x24, 0x00 }, { 0x25, 0x00 }, { 0x26, 0x40 },
	{ 0x27, 0x10 }, { 0x28, 0x00 }, { 0x2a, 0x58 }, { 0x2b, 0x00 },
	{ 0x2c, 0x01 }, { 0x2d, 0x00 }, { 0x2e, 0x00 }, { 0x2f, 0x00 },
};

static uint32_t lpc44;
static uint8_t lpc48;
static uint8_t sio2a;

static void ms7b86_sio_init(void)
{
	nuvoton_pnp_enter_conf_state(GLOBAL_DEV);
	if (CONFIG(MS7C02_SERIAL_UPDATE))
		sio2a = pnp_read_config(GLOBAL_DEV, 0x2a);
	for (size_t i = 0; i < ARRAY_SIZE(sio_global); i++)
		pnp_write_config(GLOBAL_DEV, sio_global[i].reg, sio_global[i].val);
	/* UART A clock as set by the vendor firmware */
	pnp_set_logical_device(SERIAL_DEV);
	pnp_write_config(SERIAL_DEV, 0xf0, 0x00);

	/*
	 * PWM6/FAN6 pin mux. The vendor NCT6797DPeiInit table selects LDN 0x12
	 * (LED control) and sets CR 0xed = (old & 0xeb) | 0x14. Bit 2 is what
	 * the Linux nct6775 driver uses to detect pwm6; without it fan6 still
	 * reports RPM but the PWM channel is not created.
	 */
	pnp_set_logical_device(LED_DEV);
	pnp_write_config(LED_DEV, 0xed,
			 (pnp_read_config(LED_DEV, 0xed) & 0xeb) | 0x14);

	nuvoton_pnp_exit_conf_state(GLOBAL_DEV);
}

void mainboard_bootblock_first_c(void)
{
	post_code(0xc0);
	ez_debug_leds(EZ_STAGE_BOOTBLOCK);
}

void bootblock_mainboard_early_init(void)
{
	post_code(0xc1);
	ez_debug_leds(EZ_STAGE_FCH);

	if (CONFIG(MS7C02_SERIAL_UPDATE)) {
		lpc44 = pci_read_config32(SOC_LPC_DEV, 0x44);
		lpc48 = pci_read_config8(SOC_LPC_DEV, 0x48);
	}
	lpc_enable_sio_decode(LPC_SELECT_SIO_4E4F);
	lpc_enable_decode(DECODE_ENABLE_SERIAL_PORT0);
	post_code(0xc2);

	ms7b86_sio_init();
	if (CONFIG(CONSOLE_SERIAL))
		nuvoton_enable_serial(SERIAL_DEV, CONFIG_TTYS0_BASE);
	post_code(0xc3);
}

/*
 * Setup menu store (cmos.layout, bank 0 0x60..0x7a). An all-zero area has a valid
 * checksum, so a zero-filled CMOS passed as "valid" and every option read 0: SVM,
 * IOMMU and boost off, log level 0, RAM profile Stock (2026-11-06 01:20 boot). Load
 * cmos.default unless the schema byte says the area was written by this layout.
 */
#define SETUP_SCHEMA 3

static void setup_store_check(void)
{
#if CONFIG(USE_OPTION_TABLE)
	const unsigned int schema = get_uint_option("setup_schema", 0);

	if (schema == SETUP_SCHEMA && cmos_lb_cks_valid())
		return;
	cmos_write(cmos_read(LB_CKS_LOC + 1) ^ 0xff, LB_CKS_LOC + 1);
	sanitize_cmos();
	printk(BIOS_NOTICE, "Setup: option store had schema %u, loaded defaults -> schema %u, "
	       "checksum %s\n", schema, get_uint_option("setup_schema", 0),
	       cmos_lb_cks_valid() ? "valid" : "INVALID");
#endif
}

void bootblock_mainboard_init(void)
{
	post_code(0xc4);
	if (CONFIG(MS7C02_SERIAL_UPDATE))
		printk(BIOS_INFO, "H40 pre-init LPC44=%08x LPC48=%02x SIO2A=%02x\n",
		       lpc44, lpc48, sio2a);
	/* HW monitor at the stock bases; 16-byte windows leave 0xb00 to the FCH SMBus. */
	lpc_set_wideio_range(0x0a20, 16);
	lpc_set_wideio_range(0x0a30, 16);
	setup_store_check();
	ez_debug_leds(EZ_STAGE_CONSOLE);
	ms7b86_print_previous_post_codes();
	/* Check whether the assumed LED bank actually accepts GPIO writes. */
	for (unsigned int pin = 97; pin <= 100; pin++)
		printk(BIOS_INFO, "MS7B86 LED GPIO%u: mux %02x control %08x legacy %02x\n",
		       pin, read8p(0xfed80d00 + pin), read32p(0xfed81500 + pin * 4),
		       read8p(0xfed80100 + pin));
	vermeer_irq_probe("bootblock");
}
