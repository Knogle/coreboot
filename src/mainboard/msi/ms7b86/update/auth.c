/* SPDX-License-Identifier: GPL-2.0-only */

#include <string.h>
#include <2common.h>
#include <2rsa.h>
#include <2sha.h>
#include "update.h"
#include "update_key.h"

static const struct vb2_public_key key = {
	.arrsize = 64, .n0inv = RSA_N0INV, .n = modulus, .rr = rr,
	.sig_alg = VB2_SIG_RSA2048, .hash_alg = VB2_HASH_SHA256,
};

static uint32_t read_le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t read_be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

void sha256_bytes(const uint8_t *data, size_t size, uint8_t *digest)
{
	struct vb2_sha256_context ctx;

	vb2_sha256_init(&ctx, VB2_HASH_SHA256);
	vb2_sha256_update(&ctx, data, size);
	vb2_sha256_finalize(&ctx, digest, VB2_HASH_SHA256);
}

static bool valid_self(const uint8_t *s, size_t len)
{
	/* Restrict the loader to the two segments of this EDK2 build profile. */
	return !memcmp(s, "CODE", 4) && read_be32(s + 4) == 1 &&
		read_be32(s + 8) == 56 && !read_be32(s + 12) &&
		read_be32(s + 16) == 0x800000 && read_be32(s + 20) == len - 56 &&
		read_be32(s + 24) == 0xa00000 && !memcmp(s + 28, "ENTR", 4) &&
		!read_be32(s + 32) && !read_be32(s + 36) && !read_be32(s + 40) &&
		read_be32(s + 44) >= 0x800000 && read_be32(s + 44) < 0x1200000 &&
		!read_be32(s + 48) && !read_be32(s + 52) &&
		read_le32(s + 61) == 0xa00000 && !read_le32(s + 65);
}

/* Check every unsigned field against one fixed, single-image FMP profile.
 * The signature covers MSS1, the board/format domain, SELF and the counter.
 */
uint32_t image_version(const uint8_t *h, const uint8_t *self, size_t available)
{
	/* vb2_workbuf_init aligns the 768-byte RSA workspace in this buffer. */
	static uint8_t scratch[1024];
	struct vb2_sha256_context ctx;
	struct vb2_workbuf wb;
	uint8_t digest[32], signature[256];
	uint32_t total = read_le32(h + 24);
	uint32_t version = read_le32(h + 96);

	if (total < FMP_HEADER + 69 || total > RX_SIZE || total - FMP_HEADER > available ||
	    version <= BASE_VERSION || version == UINT32_MAX ||
	    read_le32(h + 72) != total - 96 || read_le32(h + 664) != version)
		return 0;

	if (memcmp(h, fmp_template, 24) || memcmp(h + 28, fmp_template + 28, 44) ||
	    memcmp(h + 76, fmp_template + 76, 20) ||
	    memcmp(h + 100, fmp_template + 100, 300) ||
	    memcmp(h + 656, manifest_template, 8) ||
	    memcmp(h + 668, manifest_template + 12, 36) ||
	    !valid_self(self, total - FMP_HEADER))
		return 0;

	vb2_sha256_init(&ctx, VB2_HASH_SHA256);
	vb2_sha256_update(&ctx, h + 656, FMP_HEADER - 656);
	vb2_sha256_update(&ctx, self, total - FMP_HEADER);
	vb2_sha256_update(&ctx, h + 96, 8);
	vb2_sha256_finalize(&ctx, digest, VB2_HASH_SHA256);
	memcpy(signature, h + 400, sizeof(signature));
	vb2_workbuf_init(&wb, scratch, sizeof(scratch));
	if (vb2_rsa_verify_digest(&key, signature, digest, &wb) != VB2_SUCCESS)
		return 0;
	return version;
}

struct boot_choice choose_slot(const uint8_t *a, const uint8_t *b)
{
	uint32_t va = image_version(a, a + SECTOR_SIZE, SLOT_SIZE - SECTOR_SIZE);
	uint32_t vb = image_version(b, b + SECTOR_SIZE, SLOT_SIZE - SECTOR_SIZE);

	if (va && va >= vb)
		return (struct boot_choice){ SLOT_A, va, SLOT_B };
	if (vb)
		return (struct boot_choice){ SLOT_B, vb, SLOT_A };
	return (struct boot_choice){ 0, BASE_VERSION, SLOT_A };
}

bool prepare_update(uint8_t *buffer, size_t length, uint32_t previous)
{
	if (length < FMP_HEADER || length > RX_SIZE || read_le32(buffer + 24) != length ||
	    image_version(buffer, buffer + FMP_HEADER, length - FMP_HEADER) <= previous)
		return false;

	/* Dedicate one independently erasable sector to the signed header. */
	memmove(buffer + SECTOR_SIZE, buffer + FMP_HEADER, length - FMP_HEADER);
	memset(buffer + FMP_HEADER, 0xff, SECTOR_SIZE - FMP_HEADER);
	memset(buffer + SECTOR_SIZE + length - FMP_HEADER, 0xff, RX_SIZE - length);
	return true;
}

bool probe_flash(struct ident *id, uint8_t *snapshot, const uint8_t *mapped)
{
	uint8_t digest[32];

	if (!read_snapshot(id, snapshot))
		return false;
	sha256_bytes(snapshot, CHIP_SIZE / 2, digest);
	return !memcmp(digest, lower_sha256, sizeof(digest)) &&
		!memcmp(snapshot + COREBOOT_START, mapped, COREBOOT_END - COREBOOT_START);
}
