/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/psp.h>
#include <arch/io.h>
#include <bootstate.h>
#include <console/console.h>
#include <drivers/amd/ftpm/tpm.h>
#include <types.h>

/* Bank 2, separate from the SMI trace (e0..e2) and RAM recovery (e8..ee).
 * Clear every boot, before MP/SMM initialization; SMM alone sets READY. */
#define CMOS_PSP_SMM_STATUS 0xe7
#define PSP_SMM_READY 0xa5
#define PSP_SMM_REJECTED 0x5a

static void set_status(uint8_t value)
{
	outb(CMOS_PSP_SMM_STATUS, 0x72);
	outb(value, 0x73);
}

#if ENV_SMM
void psp_smm_info_result(bool success)
{
	set_status(success ? PSP_SMM_READY : PSP_SMM_REJECTED);
}
#endif

#if ENV_RAMSTAGE
static void reset_status(void *unused)
{
	set_status(0);
}
BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, reset_status, NULL);

bool amd_ftpm_platform_ready(void)
{
	outb(CMOS_PSP_SMM_STATUS, 0x72);
	return inb(0x73) == PSP_SMM_READY;
}

static void report_status(void *unused)
{
	outb(CMOS_PSP_SMM_STATUS, 0x72);
	const uint8_t status = inb(0x73);
	printk(BIOS_NOTICE, "MS7B86 fTPM: PSP SMM_INFO %s (CMOS e7=%02x)\n",
	       status == PSP_SMM_READY ? "acknowledged" :
	       status == PSP_SMM_REJECTED ? "rejected" : "not received", status);
}
BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_EXIT, report_status, NULL);
#endif
