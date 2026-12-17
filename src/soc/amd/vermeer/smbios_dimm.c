/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * SMBIOS type 17 DIMM inventory from the SPD copies ABL leaves in the APOB
 * (group 1, type 17, 0x2174 bytes), plus the configured speed and ECC state from
 * the UMC registers. Adapted from the ASRock Rack B565D4-V1L AM4 coreboot port
 * (github.com/Knogle, dimm_spd.c / smbios_memory.c, GPL-2.0-only). Every
 * rejection is logged with its reason ("Vermeer SMBIOS:") instead of silently
 * publishing nothing.
 */

#include <amdblocks/smn.h>
#include <bootstate.h>
#include <cbmem.h>
#include <console/console.h>
#include <device/dram/common.h>
#include <device/dram/ddr4.h>
#include <memory_info.h>
#include <smbios.h>
#include <string.h>
#include <types.h>

#define APOB_HEADER_BYTES	0xf8
#define APOB_MAX_BYTES		CONFIG_PSP_APOB_DRAM_SIZE
#define RECORD_HEADER_BYTES	48
#define SPD_RECORD_BYTES	0x2174
#define SPD_ROW_BYTES		532
#define SPD_ROW_HEADER_BYTES	20
#define SPD_ROWS		16
#define SPD_BYTES		512
#define DIMM_SLOTS		4

#define UMC_BASE		0x50000
#define UMC_CHANNEL_STRIDE	0x100000
#define UMC_SDP_CTRL		0x104
#define UMC_DRAM_CONFIG		0x200
#define UMC_CAP_HI		0xdf4

_Static_assert(RECORD_HEADER_BYTES + 4 + SPD_ROWS * SPD_ROW_BYTES == SPD_RECORD_BYTES,
	       "Vermeer cached-SPD record size");

struct dimm_spd {
	uint8_t channel, slot;
	uint8_t spd[SPD_BYTES];
};

static struct dimm_spd dimms[DIMM_SLOTS];
static unsigned int dimm_count;
static struct dimm_attr_ddr4_st decoded[DIMM_SLOTS];

static uint32_t le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ABL stores serial/part copies in SPD bytes 80..103; clear them and check CRCs. */
static const char *normalize_spd(const uint8_t *raw, uint8_t *spd)
{
	if (raw[2] != 0x0c)
		return "not DDR4 (byte 2)";
	if (memcmp(raw + 80, raw + 325, 4) || memcmp(raw + 84, raw + 329, 20))
		return "manufacturing copy mismatch";
	memcpy(spd, raw, SPD_BYTES);
	memset(spd + 80, 0, 24);
	if (ddr_crc16(spd, 126) != (spd[126] | spd[127] << 8))
		return "base CRC";
	if (ddr_crc16(spd + 128, 126) != (spd[254] | spd[255] << 8))
		return "module CRC";
	return NULL;
}

static bool find_spd_record(const uint8_t **record)
{
	const uint8_t *apob = (const uint8_t *)(uintptr_t)CONFIG_PSP_APOB_DRAM_ADDRESS;
	const uint32_t bytes = le32(apob + 8);

	if (le32(apob) != 0x424f5041 || le32(apob + 4) != 24) {
		printk(BIOS_ERR, "Vermeer SMBIOS: APOB signature %08x version %u unexpected\n",
		       le32(apob), le32(apob + 4));
		return false;
	}
	if (bytes < APOB_HEADER_BYTES || bytes > APOB_MAX_BYTES) {
		printk(BIOS_ERR, "Vermeer SMBIOS: APOB size %x out of range\n", bytes);
		return false;
	}
	*record = NULL;
	for (uint32_t off = le32(apob + 12); off < bytes;) {
		const uint32_t len = le32(apob + off + 12);
		if (bytes - off < RECORD_HEADER_BYTES || len < RECORD_HEADER_BYTES ||
		    len > bytes - off) {
			printk(BIOS_ERR, "Vermeer SMBIOS: APOB record at +%x has bad length %x\n",
			       off, len);
			return false;
		}
		if (le32(apob + off) == 1 && le32(apob + off + 4) == 17 && !le32(apob + off + 8)) {
			if (len != SPD_RECORD_BYTES) {
				printk(BIOS_ERR, "Vermeer SMBIOS: SPD record size %x, expected %x\n",
				       len, SPD_RECORD_BYTES);
				return false;
			}
			*record = apob + off;
		}
		off += len;
	}
	if (!*record) {
		printk(BIOS_ERR, "Vermeer SMBIOS: no APOB SPD record (group 1 type 17)\n");
		return false;
	}
	if (le32(*record + RECORD_HEADER_BYTES) != 0x202) {
		printk(BIOS_ERR, "Vermeer SMBIOS: SPD record version %x, expected 202\n",
		       le32(*record + RECORD_HEADER_BYTES));
		return false;
	}
	return true;
}

static uint16_t configured_speed(unsigned int ch, bool *known, bool *ecc)
{
	const uint32_t base = UMC_BASE + ch * UMC_CHANNEL_STRIDE;
	const uint32_t sdp = smn_read32(base + UMC_SDP_CTRL);
	const uint32_t cap = smn_read32(base + UMC_CAP_HI);
	const uint32_t cfg = smn_read32(base + UMC_DRAM_CONFIG);
	const unsigned int code = cfg & 0x7f;

	*known = sdp != UINT32_MAX && (sdp & BIT(31)) && code >= 12 && code <= 72;
	*ecc = *known && (cap & BIT(30));
	printk(BIOS_DEBUG, "Vermeer SMBIOS: UMC%u sdp %08x cap_hi %08x dram_cfg %08x -> %s %u MT/s, "
	       "ECC %u\n", ch, sdp, cap, cfg, *known ? "speed" : "speed UNKNOWN",
	       *known ? code * 200 / 3 : 0, *ecc);
	return *known ? code * 200 / 3 : 0;
}

static void prepare_memory_info(void *unused)
{
	const uint8_t *record;

	if (cbmem_find(CBMEM_ID_MEMINFO)) {
		printk(BIOS_INFO, "Vermeer SMBIOS: memory info already present, skipped\n");
		return;
	}
	if (!find_spd_record(&record))
		return;

	dimm_count = 0;
	for (unsigned int i = 0; i < SPD_ROWS; i++) {
		const uint8_t *row = record + RECORD_HEADER_BYTES + 4 + i * SPD_ROW_BYTES;
		if (!row[4])
			continue;
		if (row[4] != 1 || row[0] || row[1] >= 2 || row[2] >= 2 || dimm_count == DIMM_SLOTS) {
			printk(BIOS_ERR, "Vermeer SMBIOS: row %u has unexpected socket %u/%u/%u/%u\n",
			       i, row[0], row[1], row[2], row[4]);
			return;
		}
		struct dimm_spd *d = &dimms[dimm_count];
		const char *why = normalize_spd(row + SPD_ROW_HEADER_BYTES, d->spd);
		if (why) {
			printk(BIOS_ERR, "Vermeer SMBIOS: channel %u slot %u SPD rejected: %s\n",
			       row[1], row[2], why);
			return;
		}
		if ((d->spd[6] & 0x80) || spd_decode_ddr4(&decoded[dimm_count], d->spd) != SPD_STATUS_OK ||
		    !decoded[dimm_count].size_mb) {
			printk(BIOS_ERR, "Vermeer SMBIOS: channel %u slot %u SPD decode failed "
			       "(3DS or unsupported)\n", row[1], row[2]);
			return;
		}
		d->channel = row[1];
		d->slot = row[2];
		dimm_count++;
	}
	if (!dimm_count) {
		printk(BIOS_ERR, "Vermeer SMBIOS: SPD record has no populated rows\n");
		return;
	}

	bool known[2] = { 0 }, ecc[2] = { 0 }, all_known = true;
	uint16_t speed[2] = { 0 };
	unsigned int channels = 0, ecc_on = 0;
	for (unsigned int i = 0; i < dimm_count; i++)
		channels |= 1u << dimms[i].channel;
	for (unsigned int ch = 0; ch < 2; ch++) {
		if (!(channels & (1u << ch)))
			continue;
		speed[ch] = configured_speed(ch, &known[ch], &ecc[ch]);
		all_known &= known[ch];
		ecc_on |= ecc[ch] ? 1u << ch : 0;
	}

	struct memory_info *info = cbmem_add(CBMEM_ID_MEMINFO, sizeof(*info));
	if (!info) {
		printk(BIOS_ERR, "Vermeer SMBIOS: CBMEM allocation failed\n");
		return;
	}
	memset(info, 0, sizeof(*info));
	info->number_of_devices = DIMM_SLOTS;
	info->max_capacity_mib = 128 * 1024;
	info->ecc_type = !all_known || (ecc_on && ecc_on != channels) ? MEMORY_ARRAY_ECC_UNKNOWN :
			 ecc_on ? MEMORY_ARRAY_ECC_SINGLE_BIT : MEMORY_ARRAY_ECC_NONE;
	for (unsigned int i = 0; i < DIMM_SLOTS; i++) {
		info->dimm[i].channel_num = i / 2;
		info->dimm[i].dimm_num = i % 2;
		info->dimm[i].bank_locator = i / 2;
	}
	for (unsigned int i = 0; i < dimm_count; i++) {
		const struct dimm_spd *s = &dimms[i];
		const struct dimm_attr_ddr4_st *a = &decoded[i];
		struct dimm_info *dimm = &info->dimm[s->channel * 2 + s->slot];
		const int tck_ps = s->spd[18] * 125 + (int8_t)s->spd[125];

		dimm->dimm_size = a->size_mb;
		dimm->ddr_type = MEMORY_TYPE_DDR4;
		dimm->rank_per_dimm = a->ranks;
		dimm->channel_num = s->channel;
		dimm->dimm_num = s->slot;
		dimm->mod_type = a->dimm_type;
		dimm->bus_width = a->bus_width;
		dimm->mod_id = s->spd[320] | (uint16_t)s->spd[321] << 8;
		memcpy(dimm->serial, a->serial_number, sizeof(dimm->serial));
		memcpy(dimm->module_part_number, a->part_number, SPD_DDR4_PART_LEN);
		dimm->vdd_voltage = a->vdd_voltage;
		dimm->max_speed_mts = (!s->spd[17] && tck_ps >= 625 && tck_ps <= 1250) ?
				      2000000 / tck_ps : 0;
		dimm->configured_speed_mts = speed[s->channel];
		printk(BIOS_INFO, "Vermeer SMBIOS: DIMM ch%u slot%u %u MiB %u rank \"%.*s\" "
		       "max %u MT/s configured %u MT/s\n", s->channel, s->slot, a->size_mb, a->ranks,
		       SPD_DDR4_PART_LEN, a->part_number, dimm->max_speed_mts,
		       dimm->configured_speed_mts);
	}
	info->dimm_cnt = DIMM_SLOTS;
	printk(BIOS_INFO, "Vermeer SMBIOS: %u DIMMs published, ECC type %u\n", dimm_count,
	       info->ecc_type);
}

BOOT_STATE_INIT_ENTRY(BS_WRITE_TABLES, BS_ON_ENTRY, prepare_memory_info, NULL);
