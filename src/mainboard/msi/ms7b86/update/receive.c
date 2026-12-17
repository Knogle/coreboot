/* SPDX-License-Identifier: GPL-2.0-only */

#include <string.h>
#include "update.h"

#define STX	0x02
#define EOT	0x04
#define ACK	0x06
#define NAK	0x15
#define CAN	0x18

static uint16_t crc16(const uint8_t *block)
{
	uint16_t crc = 0;

	for (unsigned int i = 0; i < BLOCK_SIZE; i++) {
		crc ^= block[i] << 8;
		for (int bit = 0; bit < 8; bit++)
			crc = crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1;
	}
	return crc;
}

/* XMODEM-1K with CRC, bounded retries, duplicate ACK recovery and exact length. */
size_t receive_capsule(uint8_t *out)
{
	static uint8_t block[BLOCK_SIZE + 4];
	size_t used = 0;
	uint32_t total = 0;
	uint8_t seq = 1;
	unsigned int errors = 0;
	uint64_t start = update_time_ms();

	transport_put('C');
	while (errors < 12 && update_time_ms() - start < 360000) {
		int c = transport_get(5000);

		if (c == EOT && used && used == total) {
			transport_put(ACK);
			return total;
		}
		if (c != STX)
			break;
		for (size_t i = 0; i < sizeof(block); i++) {
			int byte = transport_get(250);

			if (byte < 0 || update_time_ms() - start >= 360000)
				goto cancel;
			block[i] = byte;
		}
		if ((block[0] ^ block[1]) != 0xff ||
		    crc16(block + 2) != (block[BLOCK_SIZE + 2] << 8 | block[BLOCK_SIZE + 3])) {
			errors++;
			transport_put(NAK);
			continue;
		}
		if (used && block[0] == (uint8_t)(seq - 1)) {
			errors++;
			transport_put(ACK);
			continue;
		}
		if (block[0] != seq)
			break;
		if (!used) {
			memcpy(&total, block + 2 + 24, sizeof(total));
			if (total < FMP_HEADER + 69 || total > RX_SIZE)
				break;
		}
		if (used == total)
			break;
		size_t count = total - used > BLOCK_SIZE ? BLOCK_SIZE : total - used;

		for (size_t i = count; i < BLOCK_SIZE; i++)
			if (block[2 + i] != 0x1a)
				goto cancel;
		memcpy(out + used, block + 2, count);
		used += count;
		errors = 0;
		seq++;
		transport_put(ACK);
	}
cancel:
	transport_put(CAN);
	transport_put(CAN);
	return 0;
}
