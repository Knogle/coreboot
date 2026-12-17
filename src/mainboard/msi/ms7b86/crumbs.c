/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/io.h>
#include <console/console.h>
#include <stdint.h>
#include <amdblocks/smu.h>

#include "ezdebug.h"

/*
 * Bring-up breadcrumbs, kept in CMOS bank 1 0xf0-0xff so they can be read back after the
 * board is restored to the vendor firmware:
 *   0xf0     set to 0x10 by the first bootblock instruction (pre_c.S)
 *   0xf1     set to 0x11 just before the bootblock's C code
 *   0xf2     magic 0xcb
 *   0xf3     index of the next ring slot (0..11)
 *   0xf4-ff  last 12 POST codes, oldest first starting at the index
 * The ring restarts at POST code 0xb1, the first one in bootblock C code.
 *
 * Only this range survives reflashing with the Flash BIOS button: the first vendor boot
 * after a flash clears bank 1 0xe0-0xef and bank 0 0x51-0x7f (tested 2026-10-31).
 */
/*
 * Port 0x72 takes the full 8-bit index on this FCH (0xf0 selects byte 0xf0), as used by
 * pre_c.S and by the Linux reader. coreboot's cmos_read()/cmos_write() subtract 0x80 for
 * bank 1, which lands in 0x72-0x7f instead, so they are not used here.
 */
static uint8_t crumb_read(uint8_t idx)
{
	outb(idx, 0x72);
	return inb(0x73);
}

static void crumb_write(uint8_t val, uint8_t idx)
{
	outb(idx, 0x72);
	outb(val, 0x73);
}

#define CRUMB_MAGIC_IDX	0xf2
#define CRUMB_MAGIC	0xcb
#define CRUMB_POS_IDX	0xf3
#define CRUMB_BASE	0xf4
#define CRUMB_SLOTS	12
#define POLL_MAGIC	0xd1

/* Bootblock BSS is cleared before POST b1. Preserve history before ring reset. */
static uint8_t previous_codes[CRUMB_SLOTS];
static uint8_t previous_pos;
static uint8_t previous_valid;
static uint8_t previous_poll_valid;
static uint8_t previous_poll[CRUMB_SLOTS];

void mainboard_smu_poll_snapshot(uint32_t tagged_polls, uint32_t tsc_ms, uint32_t monotonic_ms)
{
	const uint32_t words[] = { tagged_polls, tsc_ms, monotonic_ms };
	uint8_t checksum = 0xa5;
	/* Commit magic last so a reset during an update cannot validate a torn frame. */
	crumb_write(0, CRUMB_MAGIC_IDX);
	for (unsigned int i = 0; i < CRUMB_SLOTS; i++) {
		const uint8_t value = words[i / 4] >> ((i % 4) * 8);
		checksum ^= value;
		crumb_write(value, CRUMB_BASE + i);
	}
	crumb_write(checksum, CRUMB_POS_IDX);
	crumb_write(POLL_MAGIC, CRUMB_MAGIC_IDX);
}

void ms7b86_print_previous_post_codes(void)
{
	if (previous_poll_valid) {
		uint32_t words[3] = { 0 };
		for (unsigned int i = 0; i < CRUMB_SLOTS; i++)
			words[i / 4] |= (uint32_t)previous_poll[i] << ((i % 4) * 8);
		printk(BIOS_INFO, "MS7B86 previous SMU poll: polls=%u reason=%u raw-TSC=%u ms monotonic=%u ms\n",
			words[0] & 0xffffff, words[0] >> 24, words[1], words[2]);
		return;
	}
	if (!previous_valid) {
		printk(BIOS_INFO, "MS7B86 previous POST: no valid saved ring\n");
		return;
	}
	printk(BIOS_INFO, "MS7B86 previous POST (oldest to newest):");
	for (unsigned int i = 0; i < CRUMB_SLOTS; i++)
		printk(BIOS_INFO, " %02x", previous_codes[(previous_pos + i) % CRUMB_SLOTS]);
	printk(BIOS_INFO, "\n");
}

void mainboard_post(uint8_t value)
{
	if (ENV_SMM)
		return;

	uint8_t pos = crumb_read(CRUMB_POS_IDX);
	const uint8_t magic = crumb_read(CRUMB_MAGIC_IDX);
	if (ENV_BOOTBLOCK && value == 0xb1 && magic == POLL_MAGIC) {
		uint8_t checksum = 0xa5;
		for (unsigned int i = 0; i < CRUMB_SLOTS; i++) {
			previous_poll[i] = crumb_read(CRUMB_BASE + i);
			checksum ^= previous_poll[i];
		}
		previous_poll_valid = checksum == pos;
	}
	/* Keep the measurement intact through error handling until the next boot. */
	if (!(ENV_BOOTBLOCK && value == 0xb1) && magic == POLL_MAGIC)
		return;

	if (ENV_BOOTBLOCK && value == 0xb1 &&
	    crumb_read(CRUMB_MAGIC_IDX) == CRUMB_MAGIC && pos < CRUMB_SLOTS) {
		previous_pos = pos;
		for (unsigned int i = 0; i < CRUMB_SLOTS; i++)
			previous_codes[i] = crumb_read(CRUMB_BASE + i);
		previous_valid = 1;
	}

	if ((ENV_BOOTBLOCK && value == 0xb1) || crumb_read(CRUMB_MAGIC_IDX) != CRUMB_MAGIC || pos >= CRUMB_SLOTS) {
		crumb_write(CRUMB_MAGIC, CRUMB_MAGIC_IDX);
		for (unsigned int i = 0; i < CRUMB_SLOTS; i++)
			crumb_write(0, CRUMB_BASE + i);
		pos = 0;
	}

	crumb_write(value, CRUMB_BASE + pos);
	crumb_write((pos + 1) % CRUMB_SLOTS, CRUMB_POS_IDX);

	/* Independent observable ACK checkpoints if PCIe reconfiguration loses UART. */
	if (ENV_RAMSTAGE && value >= 0xe3 && value <= 0xe6) {
		static const unsigned int leds[] = { EZ_BOOT, EZ_VGA, EZ_DRAM, 0 };
		ez_debug_leds(leds[value - 0xe3]);
	}
}
