/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef MS7C02_UPDATE_H
#define MS7C02_UPDATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHIP_SIZE	0x2000000u
#define COREBOOT_START	0x1931000u
#define COREBOOT_END	0x1ffe000u
#define SLOT_A		0x1b00000u
#define SLOT_B		0x1d10000u
#define SLOT_SIZE	0x200000u
#define SECTOR_SIZE	4096u
#define FMP_HEADER	704u
#define BASE_VERSION	7u
#define RX_SIZE		(SLOT_SIZE - SECTOR_SIZE + FMP_HEADER)
#define BLOCK_SIZE	1024u

struct boot_choice {
	unsigned int active;
	unsigned int version;
	unsigned int next;
};

struct ident {
	uint8_t jedec[3];
	uint8_t sr1, sr2, sr3, bank;
};

uint32_t image_version(const uint8_t *header, const uint8_t *self, size_t available);
struct boot_choice choose_slot(const uint8_t *a, const uint8_t *b);
bool prepare_update(uint8_t *buffer, size_t length, uint32_t previous);
void sha256_bytes(const uint8_t *data, size_t size, uint8_t *digest);
bool read_snapshot(struct ident *id, uint8_t *snapshot);
bool probe_flash(struct ident *id, uint8_t *snapshot, const uint8_t *mapped);
bool install_update(uint8_t *snapshot, const uint8_t *slot, uint32_t offset);

int transport_get(unsigned int timeout_ms);
void transport_put(uint8_t byte);
size_t receive_capsule(uint8_t *out);
int flash_transfer(const void *tx, size_t n, void *rx, size_t len);
uint64_t update_time_ms(void);
void update_delay(void);

#endif
