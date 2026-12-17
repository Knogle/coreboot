/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/spi.h>
#include <arch/io.h>
#include <boot_device.h>
#include <bootmem.h>
#include <cbfs.h>
#include <console/console.h>
#include <console/uart.h>
#include <delay.h>
#include <halt.h>
#include <program_loading.h>
#include <spi-generic.h>
#include <string.h>
#include <timer.h>
#include "update.h"

#define MMIO_BASE	0xfe000000u
#define COMMAND_SIZE	8u
#define SPI_HOST_ACCESS_ROM_EN	(1u << 23)

static struct spi_slave slave;

uint64_t update_time_ms(void)
{
	struct mono_time t;

	timer_monotonic_get(&t);
	return t.microseconds / 1000;
}

void update_delay(void)
{
	udelay(20);
}

int transport_get(unsigned int timeout_ms)
{
	struct stopwatch sw;
	uint16_t port = uart_platform_base(get_uart_for_console());

	stopwatch_init_msecs_expire(&sw, timeout_ms);
	do {
		uint8_t lsr = inb(port + 5);

		if (lsr & 1) {
			uint8_t byte = inb(port);

			return lsr & 0x1e ? -1 : byte;
		}
	} while (!stopwatch_expired(&sw));
	return -1;
}

void transport_put(uint8_t byte)
{
	uart_tx_byte(get_uart_for_console(), byte);
}

int flash_transfer(const void *tx, size_t n, void *rx, size_t len)
{
	struct spi_op ops[] = {
		{ .dout = tx, .bytesout = n },
		{ .din = rx, .bytesin = len },
	};

	return spi_xfer_vector(&slave, ops, len ? 2 : 1);
}

static bool request(char *buf, unsigned int timeout_ms)
{
	for (size_t i = 0; i < COMMAND_SIZE; i++) {
		int c = transport_get(i ? 250 : timeout_ms);

		if (c < 0)
			return false;
		buf[i] = c;
	}
	return true;
}

static void report_hash(const char *label, const uint8_t *data, size_t size)
{
	static const char hex[] = "0123456789abcdef";
	uint8_t digest[32];
	char result[65];

	sha256_bytes(data, size, digest);
	for (int i = 0; i < 32; i++) {
		result[2 * i] = hex[digest[i] >> 4];
		result[2 * i + 1] = hex[digest[i] & 15];
	}
	result[64] = 0;
	printk(BIOS_NOTICE, "MS7 %s %s\n", label, result);
}

static bool claim(void)
{
	if (boot_device_spi_cs() != 0 ||
	    spi_setup_slave(CONFIG_BOOT_DEVICE_SPI_FLASH_BUS, 0, &slave) ||
	    spi_claim_bus(&slave))
		return false;

	/* Check the access bits used by flashrom's Promontory probe. */
	uint32_t access = SPI_ACCESS_MAC_ROM_EN | SPI_HOST_ACCESS_ROM_EN;
	uint32_t control = spi_read32(SPI_CNTRL0);
	uint8_t spi100 = spi_read8(SPI100_ENABLE);

	printk(BIOS_NOTICE, "MS7 SPI100 bar=%lx control=%08x mode=%02x cs=0\n",
	       spi_get_bar(), control, spi100);
	if (control == UINT32_MAX || spi100 == 0xff || !(spi100 & SPI_USE_SPI100) ||
	    (control & access) != access) {
		spi_release_bus(&slave);
		return false;
	}
	return true;
}

static void monitor(const struct boot_choice *boot, bool update)
{
	struct ident id = { 0 };
	char command[COMMAND_SIZE];
	uint8_t *snapshot = bootmem_allocate_buffer(CHIP_SIZE + SLOT_SIZE);
	uint8_t *image;
	size_t length;
	bool ok;

	if (!snapshot || !claim()) {
		printk(BIOS_ERR, "MS7 ERR buffer/bus\n");
		return;
	}
	image = snapshot + CHIP_SIZE;
	ok = probe_flash(&id, snapshot, (void *)(MMIO_BASE + COREBOOT_START));
	spi_release_bus(&slave);
	printk(BIOS_NOTICE, "MS7 ID %02x%02x%02x SR %02x/%02x/%02x EAR %02x\n",
	       id.jedec[0], id.jedec[1], id.jedec[2], id.sr1, id.sr2, id.sr3, id.bank);
	if (!ok) {
		printk(BIOS_ERR, "MS7 ERR chip/protection/mapping\n");
		return;
	}
	report_hash("PRE", snapshot, CHIP_SIZE);
	if (!update || !request(command, 15000) || memcmp(command, "MS7SEND\r", COMMAND_SIZE))
		return;

	printk(BIOS_NOTICE, "MS7 XMODEM\n");
	length = receive_capsule(image);
	if (!length || !prepare_update(image, length, boot->version)) {
		printk(BIOS_ERR, "MS7 ERR transfer/auth/version\n");
		return;
	}
	report_hash("READY", image, SLOT_SIZE);
	if (!request(command, 15000) || memcmp(command, "MS7SAVE\r", COMMAND_SIZE) || !claim()) {
		printk(BIOS_NOTICE, "MS7 CANCEL\n");
		return;
	}
	printk(BIOS_NOTICE, "MS7 WRITING %08x\n", boot->next);
	ok = install_update(snapshot, image, boot->next);
	spi_release_bus(&slave);
	if (ok)
		report_hash("POST", snapshot, CHIP_SIZE);
	else
		printk(BIOS_ERR, "MS7 ERR write/verify\n");
	/* The ROM mapping may be cached. Never execute it after modifying SPI. */
	printk(BIOS_NOTICE, "MS7 POWER CYCLE\n");
	uart_tx_flush(get_uart_for_console());
	halt();
}

int prog_locate_hook(struct prog *prog)
{
	char command[COMMAND_SIZE];
	struct boot_choice boot;
	size_t na, nb;
	uint8_t *a, *b;

	if (prog_type(prog) != PROG_PAYLOAD || strcmp(prog_name(prog), "fallback/payload"))
		return 0;

	a = cbfs_map("fallback/update-a", &na);
	b = cbfs_map("fallback/update-b", &nb);
	if (a != (void *)(MMIO_BASE + SLOT_A) || b != (void *)(MMIO_BASE + SLOT_B) ||
	    na != SLOT_SIZE || nb != SLOT_SIZE) {
		printk(BIOS_ERR, "MS7 ERR layout, using base\n");
		return 0;
	}
	boot = choose_slot(a, b);
	printk(BIOS_NOTICE, "MS7 V7-I Promontory EAR\n");
	printk(BIOS_NOTICE, "MS7 WINDOW v%u active=%08x next=%08x\n",
	       boot.version, boot.active, boot.next);
	if (request(command, 1800)) {
		if (!memcmp(command, "MS7BASE\r", COMMAND_SIZE)) {
			printk(BIOS_NOTICE, "MS7 BASE\n");
			return 0;
		}
		if (!memcmp(command, "MS7PROB\r", COMMAND_SIZE))
			monitor(&boot, false);
		if (!memcmp(command, "MS7UPD7\r", COMMAND_SIZE))
			monitor(&boot, true);
	}
	if (!boot.active)
		return 0;

	prog->cbfs_type = CBFS_TYPE_SELF;
	if (selfload_mapped(prog, (boot.active == SLOT_A ? a : b) + SECTOR_SIZE, BM_MEM_RAM))
		return 1;
	printk(BIOS_ERR, "MS7 ERR load, using base\n");
	return 0;
}
