/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Applies the options chosen in the setup menu (cfr.c). Every option's default
 * reproduces the behaviour of the image without a menu: with an untouched store
 * this file changes nothing and sends nothing to the SMU.
 *
 * PBO message IDs are from ZenStates-Core (Zen3Settings/Zen2Settings). They are
 * not confirmed against this board's SMU firmware, so each one is bounded by a
 * timeout, logged with its response, and only sent when the user asked for it.
 */

#include <amdblocks/acpimmio.h>
#include <amdblocks/smn.h>
#include <amdblocks/smu.h>
#include <arch/io.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/amd/msr.h>
#include <cpu/x86/msr.h>
#include <delay.h>
#include <device/device.h>
#include <device/pci.h>
#include <option.h>
#include <pc80/mc146818rtc.h>
#if CONFIG(USE_OPTION_TABLE)
#include "option_table.h"
#endif
#include <soc/cpu.h>
#include <soc/pci_windows.h>
#include <static.h>
#include <timer.h>
#include <types.h>

#include "setup.h"

#define VM_CR_MSR		0xc0010114
#define   VM_CR_LOCK		BIT(3)
#define   VM_CR_SVMDIS		BIT(4)
#define HWCR_CPBDIS		BIT(25)

#define PM_RTC_SHADOW_REG	0x5b
#define   PWR_PWRSTATE		BIT(2)

/* RSMU mailbox, separate from the MP1 one that send_smu_message() uses. */
#define RSMU_MSG		0x3b10524
#define RSMU_RSP		0x3b10570
#define RSMU_ARG		0x3b10a40
#define RSMU_NUM_ARGS		6
#define RSMU_RSP_OK		1

/* { RSMU id, MP1 id }; 0 means that mailbox has no such message. */
#define RSMU_MSG_PPT		0x53
#define MP1_MSG_PPT		0x3d
#define RSMU_MSG_TDC		0x54
#define MP1_MSG_TDC		0x3b
#define RSMU_MSG_EDC		0x55
#define MP1_MSG_EDC		0x3c
#define RSMU_MSG_TCTL		0x56
#define MP1_MSG_TCTL		0x3e
#define RSMU_MSG_SCALAR		0x58
#define MP1_MSG_SCALAR		0x2f
#define MP1_PBO_ENABLE		0x33
#define MP1_CO_ALL_CORES	0x36

/*
 * A cleared CMOS loses this byte, so the next boot skips overclock settings. That
 * gives a way out of an unstable setting without reflashing. It sits below the
 * bring-up crumbs at 0xf2+ in the FCH's second CMOS bank.
 */
#define CMOS2_INDEX		0x72
#define CMOS2_DATA		0x73
#define SAFE_MAGIC_IDX		0xe8
#define SAFE_MAGIC		0xa5

static bool core_svm = true;
static bool core_boost = true;

static bool cmos_was_cleared(void)
{
	outb(SAFE_MAGIC_IDX, CMOS2_INDEX);
	if (inb(CMOS2_DATA) == SAFE_MAGIC)
		return false;

	outb(SAFE_MAGIC_IDX, CMOS2_INDEX);
	outb(SAFE_MAGIC, CMOS2_DATA);
	return true;
}

/* Runs on every thread, in parallel. Uses only the values cached on the BSP. */
void vermeer_core_policy(void)
{
	msr_t msr;

	if (!core_svm) {
		msr = rdmsr(VM_CR_MSR);
		msr.lo |= VM_CR_SVMDIS | VM_CR_LOCK;
		wrmsr(VM_CR_MSR, msr);
	}

	if (!core_boost) {
		msr = rdmsr(HWCR_MSR);
		msr.lo |= HWCR_CPBDIS;
		wrmsr(HWCR_MSR, msr);
	}
}

/* Overrides of the SoC's and the PCI core's weak defaults. */
unsigned int vermeer_pcie_slot_mode(void)
{
	return get_uint_option(OPT_SLOT_MODE, 0);
}

bool pciexp_aspm_allowed(void)
{
	return get_uint_option(OPT_ASPM, 0);
}

/* Without Memory Fast Boot the saved training in flash is left alone. */
bool apob_nv_update_allowed(void)
{
	return get_uint_option(OPT_FAST_BOOT, 0);
}

bool vermeer_above_4g_window(void)
{
	return get_uint_option(OPT_REBAR, 0) || get_uint_option(OPT_ABOVE_4G, 0);
}

bool pci_rebar_allowed(const struct device *dev)
{
	return get_uint_option(OPT_REBAR, 0);
}

static void restore_defaults_if_asked(void)
{
#if CONFIG(USE_OPTION_TABLE)
	if (!get_uint_option(OPT_RESTORE_DEFAULTS, 0))
		return;
	/* Break the option checksum; sanitize_cmos() then copies cmos.default over
	   the option range only (bank 0 0x60..0x7a and the checksum). */
	const uint8_t lo = cmos_read(LB_CKS_LOC + 1);
	cmos_write(lo ^ 0xff, LB_CKS_LOC + 1);
	sanitize_cmos();
	printk(BIOS_NOTICE, "Setup: restored defaults (checksum now %s)\n",
	       cmos_lb_cks_valid() ? "valid" : "INVALID");
#endif
}

static void apply_early_options(void *unused)
{
	restore_defaults_if_asked();

	struct device *iommu = DEV_PTR(iommu);
	const unsigned int pwr = get_uint_option(OPT_POWER_FAIL,
						 CONFIG_MAINBOARD_POWER_FAILURE_STATE);
	/* Register encoding: 0 off, 1 on, 3 previous. Menu value 2 means previous. */
	const uint8_t pwr_bits = pwr == 1 ? 1 : pwr == 2 ? 3 : 0;

	core_svm = get_uint_option(OPT_SVM, 1);
	core_boost = get_uint_option(OPT_BOOST, 1);
	pm_write8(PM_RTC_SHADOW_REG, PWR_PWRSTATE | pwr_bits);

	if (iommu)
		iommu->enabled = get_uint_option(OPT_IOMMU, 1);

	printk(BIOS_INFO, "Setup: SVM %d, boost %d, IOMMU %d, C-states %d, power-fail %u\n",
	       core_svm, core_boost, iommu ? iommu->enabled : -1,
	       get_uint_option(OPT_CSTATES, 1), pwr);
}
BOOT_STATE_INIT_ENTRY(BS_DEV_INIT_CHIPS, BS_ON_ENTRY, apply_early_options, NULL);

/*
 * After a CMOS clear or RTC power loss the bootblock's default load does not stick
 * (2026-11-12 18:20 and 19:44: "schema 0, checksum INVALID"). Try again once the RTC
 * has been set up, so that the next boot and the setup menu find a valid store.
 */
static void recheck_option_store(void *unused)
{
#if CONFIG(USE_OPTION_TABLE)
	const unsigned int schema = get_uint_option("setup_schema", 0);

	if (schema == 3 && cmos_lb_cks_valid())
		return;
	cmos_write(cmos_read(LB_CKS_LOC + 1) ^ 0xff, LB_CKS_LOC + 1);
	sanitize_cmos();
	printk(BIOS_NOTICE, "Setup: option store was invalid after RTC init (schema %u), "
	       "loaded defaults: schema %u, checksum %s\n", schema,
	       get_uint_option("setup_schema", 0), cmos_lb_cks_valid() ? "valid" : "INVALID");
#endif
}
BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_ENTRY, recheck_option_store, NULL);

static uint32_t rsmu_send(uint32_t msg, uint32_t arg)
{
	struct stopwatch sw;
	uint32_t rsp;

	smn_write32(RSMU_RSP, 0);
	for (unsigned int i = 0; i < RSMU_NUM_ARGS; i++)
		smn_write32(RSMU_ARG + i * sizeof(uint32_t), i ? 0 : arg);
	smn_write32(RSMU_MSG, msg);

	stopwatch_init_msecs_expire(&sw, 500);
	while (!(rsp = smn_read32(RSMU_RSP))) {
		if (stopwatch_expired(&sw))
			return 0;
		udelay(100);
	}
	return rsp;
}

static uint32_t mp1_send(uint32_t msg, uint32_t arg)
{
	struct smu_payload payload = { .msg = { arg } };

	return send_smu_message_raw((enum smu_message_id)msg, &payload);
}

/* The same order ZenStates-Core uses: RSMU, then MP1 if RSMU did not accept it. */
static void pbo_send(const char *name, uint32_t rsmu, uint32_t mp1, uint32_t arg)
{
	const uint32_t rsp = rsmu_send(rsmu, arg);

	if (rsp == RSMU_RSP_OK) {
		printk(BIOS_INFO, "Setup: PBO %s = %u: RSMU %#x accepted\n", name, arg, rsmu);
		return;
	}

	printk(BIOS_WARNING, "Setup: PBO %s = %u: RSMU %#x response %#x, MP1 %#x response %#x\n",
	       name, arg, rsmu, rsp, mp1, mp1_send(mp1, arg));
}

static void apply_pbo(void *unused)
{
	const bool cleared = cmos_was_cleared();

	if (!get_uint_option(OPT_PBO, 0))
		return;

	if (cleared) {
		printk(BIOS_WARNING, "Setup: CMOS was cleared, skipping PBO for this boot\n");
		return;
	}

	const unsigned int ppt = get_uint_option(OPT_PBO_PPT, 0);
	const unsigned int tdc = get_uint_option(OPT_PBO_TDC, 0);
	const unsigned int edc = get_uint_option(OPT_PBO_EDC, 0);
	const unsigned int tctl = get_uint_option(OPT_PBO_TCTL, 0);
	const unsigned int scalar = get_uint_option(OPT_PBO_SCALAR, 0);
	const unsigned int co = get_uint_option(OPT_PBO_CO, 0);

	printk(BIOS_INFO, "Setup: PBO enable: MP1 %#x response %#x\n", MP1_PBO_ENABLE,
	       mp1_send(MP1_PBO_ENABLE, 0));

	/* The SMU takes mW and mA, the menu shows W and A. */
	if (ppt)
		pbo_send("PPT mW", RSMU_MSG_PPT, MP1_MSG_PPT, ppt * 1000);
	if (tdc)
		pbo_send("TDC mA", RSMU_MSG_TDC, MP1_MSG_TDC, tdc * 1000);
	if (edc)
		pbo_send("EDC mA", RSMU_MSG_EDC, MP1_MSG_EDC, edc * 1000);
	if (tctl)
		pbo_send("Tctl C", RSMU_MSG_TCTL, MP1_MSG_TCTL, tctl);
	if (scalar)
		pbo_send("scalar x100", RSMU_MSG_SCALAR, MP1_MSG_SCALAR, scalar * 100);
	if (co) {
		/* Negative all-core margin, in the mailbox's 16-bit two's complement. */
		const uint32_t arg = (0x100000 - co) & 0xffff;

		printk(BIOS_INFO, "Setup: PBO curve optimizer -%u: MP1 %#x response %#x\n",
		       co, MP1_CO_ALL_CORES, mp1_send(MP1_CO_ALL_CORES, arg));
	}
}
/* Last, so that nothing later in coreboot reprograms what this sets. */
BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_ENTRY, apply_pbo, NULL);
