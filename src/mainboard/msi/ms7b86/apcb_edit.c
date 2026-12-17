/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Edits tokens in an APCB image, the same structure MSI's setup writes. Built for
 * ramstage and for the host test in tools/, so it uses only memmove and integers.
 */

#include "apcb_edit.h"

#define APCB_HDR_SIZE		0x04
#define APCB_TOTAL_SIZE		0x08
#define APCB_CHECKSUM		0x10
#define GROUP_HDR_SIZE		0x06
#define GROUP_TOTAL_SIZE	0x0c
#define ENTRY_TYPE		0x02
#define ENTRY_SIZE		0x04
#define ENTRY_INSTANCE		0x06
#define ENTRY_BOARD		0x0b
#define ENTRY_HEADER		16
#define TOKEN_SIZE		8

/* setup writes user settings to instance 0, board mask 2. */
#define TARGET_INSTANCE		0
#define TARGET_BOARD		2

static uint16_t rd16(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

static uint32_t rd32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = v;
	p[1] = v >> 8;
}

static void wr32(uint8_t *p, uint32_t v)
{
	wr16(p, v);
	wr16(p + 2, v >> 16);
}

int apcb_checksum_ok(const uint8_t *apcb, size_t capacity)
{
	uint8_t sum = 0;

	if (capacity < 0x20 || rd32(apcb) != 0x42435041 /* "APCB" */)
		return 0;

	const uint32_t total = rd32(apcb + APCB_TOTAL_SIZE);
	if (total > capacity)
		return 0;

	for (uint32_t i = 0; i < total; i++)
		sum += apcb[i];
	return sum == 0;
}

static void apcb_fix_checksum(uint8_t *apcb)
{
	const uint32_t total = rd32(apcb + APCB_TOTAL_SIZE);
	uint8_t sum = 0;

	apcb[APCB_CHECKSUM] = 0;
	for (uint32_t i = 0; i < total; i++)
		sum += apcb[i];
	apcb[APCB_CHECKSUM] = -sum;
}

/* Find the token group and the entry for this width. 0 if the layout is not as expected. */
static int find_entry(const uint8_t *apcb, unsigned int width, uint8_t board,
		      uint32_t *group, uint32_t *entry)
{
	const uint32_t total = rd32(apcb + APCB_TOTAL_SIZE);
	uint32_t o = rd16(apcb + APCB_HDR_SIZE);

	while (o + 16 <= total) {
		const uint32_t size = rd32(apcb + o + GROUP_TOTAL_SIZE);

		if (size < 16 || o + size > total)
			return 0;

		if (rd32(apcb + o) == 0x4e4b4f54 /* "TOKN" */) {
			const uint32_t end = o + size;
			uint32_t e = o + rd16(apcb + o + GROUP_HDR_SIZE);

			*group = o;
			while (e + ENTRY_HEADER <= end) {
				const uint16_t esize = rd16(apcb + e + ENTRY_SIZE);

				if (esize < ENTRY_HEADER || e + esize > end)
					return 0;
				if (rd16(apcb + e + ENTRY_TYPE) == (width == 2 ? 2 : 1) &&
				    rd16(apcb + e + ENTRY_INSTANCE) == TARGET_INSTANCE &&
				    apcb[e + ENTRY_BOARD] == board) {
					*entry = e;
					return 1;
				}
				e += esize;
			}
			return 0;
		}
		o += size;
	}
	return 0;
}

int apcb_set_token(uint8_t *apcb, size_t capacity, uint32_t id, unsigned int width,
		   uint32_t value)
{
	uint32_t group, entry;

	if (width != 1 && width != 2)
		return -1;
	if (!apcb_checksum_ok(apcb, capacity))
		return -1;
	if (!find_entry(apcb, width, TARGET_BOARD, &group, &entry)) {
		/* Stock has empty instance-0 records for board mask 0x10. Insert a
		 * user record before the matching type, retaining its header format.
		 * Reserve the first token too, so an out-of-space error is atomic. */
		const uint32_t total = rd32(apcb + APCB_TOTAL_SIZE);
		if (!find_entry(apcb, width, 0x10, &group, &entry) ||
		    rd16(apcb + entry + ENTRY_SIZE) != ENTRY_HEADER ||
		    total + ENTRY_HEADER + TOKEN_SIZE > capacity)
			return -1;
		memmove(apcb + entry + ENTRY_HEADER, apcb + entry, total - entry);
		apcb[entry + ENTRY_BOARD] = TARGET_BOARD;
		wr32(apcb + group + GROUP_TOTAL_SIZE,
		     rd32(apcb + group + GROUP_TOTAL_SIZE) + ENTRY_HEADER);
		wr32(apcb + APCB_TOTAL_SIZE, total + ENTRY_HEADER);
	}

	const uint16_t esize = rd16(apcb + entry + ENTRY_SIZE);
	const uint32_t first = entry + ENTRY_HEADER;
	const uint32_t count = (esize - ENTRY_HEADER) / TOKEN_SIZE;
	uint32_t at = first + count * TOKEN_SIZE;

	/* Tokens are kept sorted by ID, so stop at the first one that is not below it. */
	for (uint32_t i = 0; i < count; i++) {
		const uint32_t o = first + i * TOKEN_SIZE;
		const uint32_t have = rd32(apcb + o);

		if (have == id) {
			wr32(apcb + o + 4, value);
			apcb_fix_checksum(apcb);
			return 0;
		}
		if (have > id) {
			at = o;
			break;
		}
	}

	const uint32_t total = rd32(apcb + APCB_TOTAL_SIZE);
	if (total + TOKEN_SIZE > capacity)
		return -1;

	memmove(apcb + at + TOKEN_SIZE, apcb + at, total - at);
	wr32(apcb + at, id);
	wr32(apcb + at + 4, value);
	wr16(apcb + entry + ENTRY_SIZE, esize + TOKEN_SIZE);
	wr32(apcb + group + GROUP_TOTAL_SIZE, rd32(apcb + group + GROUP_TOTAL_SIZE) + TOKEN_SIZE);
	wr32(apcb + APCB_TOTAL_SIZE, total + TOKEN_SIZE);
	apcb_fix_checksum(apcb);
	return 0;
}

int apcb_get_token(const uint8_t *apcb, size_t capacity, uint32_t id, uint32_t *value)
{
	if (!apcb_checksum_ok(apcb, capacity))
		return -1;

	const uint32_t total = rd32(apcb + APCB_TOTAL_SIZE);
	uint32_t o = rd16(apcb + APCB_HDR_SIZE);

	while (o + 16 <= total) {
		const uint32_t size = rd32(apcb + o + GROUP_TOTAL_SIZE);

		if (size < 16 || o + size > total)
			return -1;
		if (rd32(apcb + o) == 0x4e4b4f54) {
			const uint32_t end = o + size;
			uint32_t e = o + rd16(apcb + o + GROUP_HDR_SIZE);

			while (e + ENTRY_HEADER <= end) {
				const uint16_t esize = rd16(apcb + e + ENTRY_SIZE);

				if (esize < ENTRY_HEADER || e + esize > end)
					return -1;
				for (uint32_t t = e + ENTRY_HEADER; t + TOKEN_SIZE <= e + esize;
				     t += TOKEN_SIZE) {
					if (rd32(apcb + t) == id) {
						*value = rd32(apcb + t + 4);
						return 0;
					}
				}
				e += esize;
			}
		}
		o += size;
	}
	return -1;
}
