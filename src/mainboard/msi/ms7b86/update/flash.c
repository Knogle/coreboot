/* SPDX-License-Identifier: GPL-2.0-only */

#include <string.h>
#include "update.h"

/* Use the flashrom v1.6.0 Promontory write protocol (sb600spi.c, spi25.c).
 * A separate native four-byte read path verifies the physical addresses.
 */
#define READ4		0x13
#define READ3		0x03
#define PROGRAM3	0x02
#define ERASE3		0x20
#define READ_EAR	0xc8
#define WRITE_EAR	0xc5
#define WREN		0x06
#define WRDI		0x04
#define BUSY		0x01
#define WEL		0x02
#define BURST		64u

static int command(uint8_t cmd, void *data, size_t size)
{
	return flash_transfer(&cmd, 1, data, size);
}

static bool identify(struct ident *id)
{
	static const uint8_t jedec[] = { 0xef, 0x60, 0x19 };

	if (command(0x9f, id->jedec, 3) || memcmp(id->jedec, jedec, 3) ||
	    command(0x05, &id->sr1, 1) || command(0x35, &id->sr2, 1) ||
	    command(0x15, &id->sr3, 1))
		return false;

	/* Require three-byte mode. Never change ADS, SPI speed or protection. */
	return !(id->sr1 & 0x3f) && !(id->sr2 & 0xc0) && !(id->sr3 & 0x05) &&
		!command(READ_EAR, &id->bank, 1) && id->bank <= 1;
}

static bool read_bytes(uint32_t addr, uint8_t *dst, size_t size)
{
	if (addr > CHIP_SIZE || size > CHIP_SIZE - addr || size % BURST)
		return false;

	while (size) {
		uint8_t cmd[] = { READ4, addr >> 24, addr >> 16, addr >> 8, addr };

		if (flash_transfer(cmd, sizeof(cmd), dst, BURST))
			return false;
		addr += BURST;
		dst += BURST;
		size -= BURST;
	}
	return true;
}

bool read_snapshot(struct ident *id, uint8_t *snapshot)
{
	return identify(id) && read_bytes(0, snapshot, CHIP_SIZE);
}

static bool matches(uint32_t addr, const uint8_t *expected, size_t size)
{
	static uint8_t sector[SECTOR_SIZE];

	while (size) {
		if (size < SECTOR_SIZE || !read_bytes(addr, sector, SECTOR_SIZE) ||
		    memcmp(sector, expected, SECTOR_SIZE))
			return false;
		size -= SECTOR_SIZE;
		addr += SECTOR_SIZE;
		expected += SECTOR_SIZE;
	}
	return true;
}

static bool wait_idle(unsigned int timeout_ms, uint8_t *status)
{
	uint64_t start = update_time_ms();

	do {
		if (command(0x05, status, 1))
			return false;
		if (!(*status & BUSY))
			return true;
		update_delay();
	} while (update_time_ms() - start < timeout_ms);
	return false;
}

static bool enable_write(void)
{
	uint8_t status;

	return !command(WREN, NULL, 0) && !command(0x05, &status, 1) &&
		(status & 0x3f) == WEL;
}

static bool select_bank(uint8_t bank)
{
	uint8_t status, current;
	uint8_t cmd[] = { WRITE_EAR, bank };

	if (bank > 1 || !wait_idle(3000, &status))
		return false;
	if ((status & WEL) && command(WRDI, NULL, 0))
		return false;
	if (command(READ_EAR, &current, 1))
		return false;
	if (current != bank) {
		if (!enable_write() || flash_transfer(cmd, sizeof(cmd), NULL, 0) ||
		    !wait_idle(50, &status) || command(WRDI, NULL, 0))
			return false;
	}
	return !command(READ_EAR, &current, 1) && current == bank &&
		!command(0x05, &status, 1) && !(status & (WEL | BUSY));
}

/* Prove the bank using the unique immutable CBFS header directly before
 * the slot. Even a blank slot must be distinguishable from its low alias.
 */
static bool bank_matches(const uint8_t *snapshot, uint32_t slot)
{
	uint32_t addr = slot - BURST;
	uint8_t cmd[] = { READ3, addr >> 16, addr >> 8, addr };
	uint8_t data[BURST];

	return memcmp(snapshot + addr, snapshot + addr - CHIP_SIZE / 2, BURST) &&
		!flash_transfer(cmd, sizeof(cmd), data, sizeof(data)) &&
		!memcmp(data, snapshot + addr, BURST);
}

static bool modify(uint32_t slot, uint32_t addr, const uint8_t *data)
{
	uint8_t cmd[4 + BURST] = { data ? PROGRAM3 : ERASE3, addr >> 16, addr >> 8, addr };
	uint8_t bank, status;

	if ((slot != SLOT_A && slot != SLOT_B) || addr < slot || addr >= slot + SLOT_SIZE ||
	    addr % (data ? BURST : SECTOR_SIZE) || (addr >> 24) != 1)
		return false;
	if (data)
		memcpy(cmd + 4, data, BURST);

	return !command(READ_EAR, &bank, 1) && bank == 1 && enable_write() &&
		!flash_transfer(cmd, data ? sizeof(cmd) : 4, NULL, 0) &&
		wait_idle(data ? 50u : 3000u, &status) && !(status & WEL);
}

static bool erased(const uint8_t *data, size_t size)
{
	for (size_t i = 0; i < size; i++)
		if (data[i] != 0xff)
			return false;
	return true;
}

static bool write_slot(const uint8_t *before, const uint8_t *image, uint32_t slot)
{
	/* A missing or partially written first sector cannot pass authentication. */
	if (!erased(before, SECTOR_SIZE) && !modify(slot, slot, NULL))
		return false;
	for (size_t i = SECTOR_SIZE; i < SLOT_SIZE; i += SECTOR_SIZE) {
		if (!memcmp(before + i, image + i, SECTOR_SIZE))
			continue;
		if (!erased(before + i, SECTOR_SIZE) && !modify(slot, slot + i, NULL))
			return false;
		for (size_t j = i; j < i + SECTOR_SIZE; j += BURST) {
			if (!erased(image + j, BURST) && !modify(slot, slot + j, image + j))
				return false;
		}
	}
	if (!matches(slot + SECTOR_SIZE, image + SECTOR_SIZE, SLOT_SIZE - SECTOR_SIZE))
		return false;

	/* Program the FMP GUID and length last, only after full body verification. */
	for (size_t i = FMP_HEADER; i; i -= BURST)
		if (!modify(slot, slot + i - BURST, image + i - BURST))
			return false;
	return matches(slot, image, SECTOR_SIZE);
}

bool install_update(uint8_t *snapshot, const uint8_t *image, uint32_t slot)
{
	struct ident id;
	struct boot_choice boot = choose_slot(snapshot + SLOT_A, snapshot + SLOT_B);
	uint32_t version = image_version(image, image + SECTOR_SIZE, SLOT_SIZE - SECTOR_SIZE);

	if (slot != boot.next || version <= boot.version || !identify(&id) ||
	    !matches(0, snapshot, CHIP_SIZE))
		return false;

	bool ok = select_bank(1) && bank_matches(snapshot, slot) &&
		write_slot(snapshot + slot, image, slot);

	/* Also restore the volatile register after a failed transfer, if idle. */
	if (!select_bank(id.bank) || !ok)
		return false;

	/* Verify every byte, including the lower bank and the old bootable slot. */
	memcpy(snapshot + slot, image, SLOT_SIZE);
	return identify(&id) && matches(0, snapshot, CHIP_SIZE);
}
