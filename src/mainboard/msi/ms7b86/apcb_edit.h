/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef MS7B86_APCB_EDIT_H
#define MS7B86_APCB_EDIT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define APCB_FLASH_OFFSET	0x5e4000
#define APCB_FLASH_SIZE		0x1000

#define TOKEN_MEM_CLOCK		0xe0604ce9
#define TOKEN_OVERCLOCK		0x593292be

/* 1 if the signature, size and checksum are all valid. */
int apcb_checksum_ok(const uint8_t *apcb, size_t capacity);

/* Set or insert a 1- or 2-byte token and fix the checksum. Returns 0 on success. */
int apcb_set_token(uint8_t *apcb, size_t capacity, uint32_t id, unsigned int width,
		   uint32_t value);

/* Returns 0 and fills in value when the token exists in any token entry. */
int apcb_get_token(const uint8_t *apcb, size_t capacity, uint32_t id, uint32_t *value);

#endif /* MS7B86_APCB_EDIT_H */
