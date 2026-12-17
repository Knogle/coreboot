/* SPDX-License-Identifier: GPL-2.0-only */

/* ACPI - create the Fixed ACPI Description Tables (FADT) */

#include <acpi/acpi.h>
#include <acpi/acpigen.h>
#include <amdblocks/acp.h>
#include <amdblocks/acpi.h>
#include <amdblocks/cppc.h>
#include <option.h>
#include <amdblocks/cpu.h>
#include <amdblocks/acpimmio.h>
#include <amdblocks/ioapic.h>
#include <arch/ioapic.h>
#include <arch/smp/mpspec.h>
#include <console/console.h>
#include <cpu/amd/cpuid.h>
#include <device/device.h>
#include <soc/iomap.h>
#include <static.h>
#include <types.h>
#include "chip.h"

/*
 * Reference section 5.2.9 Fixed ACPI Description Table (FADT)
 * in the ACPI 3.0b specification.
 */
void acpi_fill_fadt(acpi_fadt_t *fadt)
{
	const struct soc_amd_vermeer_config *cfg = config_of_soc();

	printk(BIOS_DEBUG, "pm_base: 0x%04x\n", ACPI_IO_BASE);

	fadt->pm1a_evt_blk = ACPI_PM_EVT_BLK;
	fadt->pm1a_cnt_blk = ACPI_PM1_CNT_BLK;
	fadt->pm_tmr_blk = ACPI_PM_TMR_BLK;
	fadt->gpe0_blk = ACPI_GPE0_BLK;

	fadt->pm1_evt_len = 4;	/* 32 bits */
	fadt->pm1_cnt_len = 2;	/* 16 bits */
	fadt->pm_tmr_len = 4;	/* 32 bits */
	fadt->gpe0_blk_len = 8;	/* 64 bits */

	fill_fadt_extended_pm_io(fadt);

	fadt->iapc_boot_arch = cfg->common_config.fadt_boot_arch; /* legacy free default */
	fadt->flags |=	ACPI_FADT_WBINVD | /* See table 5-34 ACPI 6.3 spec */
			ACPI_FADT_C1_SUPPORTED |
			ACPI_FADT_SLEEP_BUTTON |
			ACPI_FADT_S4_RTC_WAKE |
			ACPI_FADT_32BIT_TIMER |
			ACPI_FADT_PCI_EXPRESS_WAKE |
			ACPI_FADT_PLATFORM_CLOCK |
			ACPI_FADT_S4_RTC_VALID |
			ACPI_FADT_REMOTE_POWER_ON;

	fadt->flags |= cfg->common_config.fadt_flags; /* additional board-specific flags */

	if (CONFIG(VERMEER_ACPI_ENABLED_AT_BOOT)) {
		/*
		 * Software SMIs from the OS do not reach the SMM handler yet (2026-11-04:
		 * "ACPI: Unable to enable ACPI", PM1_CNT stays 0 after `out 0xb2, 0xe1`),
		 * so hand off in ACPI mode: SCI_EN is set in soc_finalize() and SMI_CMD = 0
		 * tells the OS no mode transition is needed (ACPI 6.x, 5.2.9).
		 */
		fadt->smi_cmd = 0;
		fadt->acpi_enable = 0;
		fadt->acpi_disable = 0;
	}
}

unsigned long soc_acpi_write_tables(const struct device *device, unsigned long current,
				    acpi_rsdp_t *rsdp)
{
	/* IVRS */
	current = acpi_add_ivrs_table(current, rsdp);


	return current;
}

const acpi_cstate_t cstate_cfg_table[] = {
	[0] = {
		.ctype = 1,
		.latency = 1,
		.power = 0,
	},
	[1] = {
		.ctype = 2,
		.latency = 0x12,
		.power = 0,
	},
#if !CONFIG(VERMEER_CCX_STOCK_DXE) && !CONFIG(VERMEER_CCX_MASKED_ONLY)
	/* Stock publishes only C1 and C2 (CC6 via I/O 0x414, latency 0x12). */
	[2] = {
		.ctype = 3,
		.latency = 350,
		.power = 0,
	},
#endif
};

const acpi_cstate_t *get_cstate_config_data(size_t *size)
{
	/* The setup menu can limit the OS to C1, the first entry. */
	*size = get_uint_option("c_states", 1) ? ARRAY_SIZE(cstate_cfg_table) : 1;
	return cstate_cfg_table;
}
