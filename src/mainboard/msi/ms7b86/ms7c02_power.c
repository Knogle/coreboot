/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/smn.h>
#include <amdblocks/smu.h>
#include <arch/cpu.h>
#include <bootstate.h>
#include <cbmem.h>
#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <console/console.h>
#include <cpu/x86/cache.h>
#include <device/device.h>
#include <string.h>
#include "update/update.h"

#define PP_CBMEM_ID	0x50505442
#define PP_OWNER_SIZE	0x1000
#define PP_SIZE		0x304
#define PP_THREADS	32
#define POWER_FEATURES	0x3f /* Data calculation, PPT, TDC, thermal, FIT, EDC */
#define CCLK_DPM	BIT(8)
#define TCTL_LIMIT_C	85

/* MSI H.40 SmuV11DxeVMR, AM4 fixup for the two 105 W entries. */
static void fill_powerplay(uint8_t *pp)
{
	static const uint8_t fan[] = { 1, 5, 50, 51, 75, 100, 0, 35, 70, 0, 1 };

	memset(pp, 0, PP_OWNER_SIZE);
	write_le32(pp + 0x14, 1000);
	memcpy(pp + 0x24, fan, sizeof(fan));
	/* Full-scale telemetry calibration for VDDCR_CPU and VDDCR_SOC. */
	write_le32(pp + 0x54, 206);
	write_le32(pp + 0x5c, 93);
	write_le16(pp + 0x6d, 0x0101);
	write_le16(pp + 0x7c, PP_THREADS);
	memset(pp + 0x80, 0xff, 256 * sizeof(uint16_t));
	for (unsigned int i = 0; i < PP_THREADS; i++)
		write_le16(pp + 0x80 + 2 * i, i);
}

static bool valid_topology(void)
{
	const struct device *dev;
	uint32_t seen = 0;

	for (dev = all_devices; dev; dev = dev->next) {
		if (!is_enabled_cpu(dev))
			continue;

		unsigned int id = dev->path.apic.apic_id;

		if (id >= PP_THREADS || (seen & BIT(id)))
			return false;
		seen |= BIT(id);
	}
	return seen == UINT32_MAX;
}

static bool request(enum smu_message_id id, uint32_t arg, uint32_t *result)
{
	struct smu_payload data = { .msg = { arg } };
	int32_t status = send_smu_message_raw(id, &data);

	printk(BIOS_NOTICE, "MS7C02 SMU id=%02x arg=%08x status=%08x data=%08x\n",
	       id, arg, status, data.msg[0]);
	if (status != SMU_MESG_RESP_OK)
		return false;
	if (result)
		*result = data.msg[0];
	return true;
}

static bool import_powerplay(void)
{
	const struct cbmem_entry *entry;
	void *owner;

	/* Keep the table reserved even after an ambiguous SMU response. */
	if (cbmem_entry_find(PP_CBMEM_ID))
		return false;
	owner = cbmem_add(PP_CBMEM_ID, PP_OWNER_SIZE);
	entry = cbmem_entry_find(PP_CBMEM_ID);
	if (!owner || !entry || cbmem_entry_start(entry) != owner ||
	    cbmem_entry_size(entry) != PP_OWNER_SIZE ||
	    (uintptr_t)owner > UINT32_MAX - PP_OWNER_SIZE)
		return false;

	fill_powerplay(owner);
	if (!request(SMC_MSG_SET_POWERPLAY_ADDRESS, (uintptr_t)owner, NULL))
		return false;
	wbinvd();
	return request(SMC_MSG_IMPORT_POWERPLAY, PP_SIZE, NULL);
}

static void setup_cpu_power(void *unused)
{
	uint32_t version, sku;
	uint32_t features = POWER_FEATURES;

	/* One-boot lab control only. No state persists across cold starts. */
	printk(BIOS_NOTICE, "MS7C02 V27 A=control S=skip default=CCLK\n");
	int mode = transport_get(1000);

	if (mode == 'S' || CONFIG(VERMEER_SMU_DXE_REPLAY) ||
	    cpuid_eax(1) != 0x00a20f12 || !valid_topology()) {
		printk(BIOS_WARNING, "MS7C02 V27 skipped, mode=%d or topology\n", mode);
		return;
	}

	if (smn_read32(SMN_SMU_MESG_RESP) != SMU_MESG_RESP_OK ||
	    !request(SMC_MSG_GET_SMU_VERSION, 0, &version) || version != 0x00384c00 ||
	    !request(SMC_MSG_GET_TDP_TJMAX, 0, &sku) ||
	    (sku != 0x0069005a && sku != 0x0069005f) || !import_powerplay()) {
		printk(BIOS_WARNING, "MS7C02 V27 power setup incomplete\n");
		return;
	}

	if (mode != 'A')
		features |= CCLK_DPM;

	/* Feature activation initializes the thermal controller. */
	if (request(SMC_MSG_ENABLE_SMU_FEATURES, features, NULL) &&
	    request(SMC_MSG_SET_TCTL_LIMIT, TCTL_LIMIT_C, NULL))
		printk(BIOS_NOTICE, "MS7C02 V27 accepted mask=%08x Tctl=%uC\n",
		       features, TCTL_LIMIT_C);
	else
		printk(BIOS_WARNING, "MS7C02 V27 feature or temperature request failed\n");
}

BOOT_STATE_INIT_ENTRY(BS_WRITE_TABLES, BS_ON_ENTRY, setup_cpu_power, NULL);
