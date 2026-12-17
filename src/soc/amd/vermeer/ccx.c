/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/smn.h>
#include <arch/cache.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/amd/msr.h>
#include <cpu/amd/mtrr.h>
#include <cpu/x86/cache.h>
#include <cpu/x86/smm.h>
#include <cpu/x86/msr.h>
#include <cpu/x86/mtrr.h>
#include <delay.h>
#include <device/mmio.h>
#include <soc/ap_stub.h>
#include <soc/cpu.h>
#include <string.h>
#include <timer.h>
#include <types.h>

/*
 * On Zen 3 the application processors stay in reset until the BSP sets their bit in
 * SMU::PWR::THREAD_ENABLE. They then start at the BSP's reset vector (the end of the BIOS
 * image the PSP copied to DRAM, with the same CS base), not at a SIPI vector, and INIT/SIPI
 * does nothing before that. On Cezanne this is done by FSP; AMD's openSIL does it with
 * SmuLaunchThread(). Register layout from Oxide's illumos amdzen headers (ccd.h).
 *
 * Each AP is released early into a real-mode stub at the reset vector (ap_stub.S) that
 * loads the BSP's memory-map MSRs, counts itself in and waits. When coreboot's MP init
 * would send INIT-SIPI-SIPI, vermeer_start_aps() (mp_ops.start_aps) sets the stub's go flag
 * instead, and the APs jump to the SIPI vector themselves. The stub is removed after MP
 * init.
 */

#define SMUPWR_BASE(ccd)	(0x30081000 + ((uint32_t)(ccd) << 25))
#define SMUPWR_CCD_DIE_ID	0x00
#define SMUPWR_THREAD_EN	0x18
#define SMUPWR_THREAD_CFG	0x1c
#define   THREAD_CFG_SMT_1T	BIT(8)
#define SMUPWR_CORE_EN		0x24

#define MAX_CCDS		8

/* The bootblock ends at ROMSTAGE_ADDR; real-mode CS base is 64 KiB below that. */
#define STUB_ADDR		(CONFIG_ROMSTAGE_ADDR - VERMEER_AP_STUB_SIZE)

extern const uint8_t vermeer_ap_stub[];

_Static_assert(SMM_DEFAULT_BASE == 0x30000, "ap_stub.S jumps to 0x3000:0000");

/* MSRs that AGESA/openSIL copy from the BSP to every AP before running it */
static const uint32_t ap_sync_msrs[] = {
	SYSCFG_MSR,
	HWCR_MSR,
	TOP_MEM_MSR,
	TOP_MEM2_MSR,
	MMIO_CONF_BASE,
	MSR_CSTATE_ADDRESS,
	/*
	 * The low-memory SIPI vector must already decode to DRAM before entering it.
	 * SYSCFG alone is insufficient: with reset fixed MTRRs the other cores route
	 * those accesses to MMIO. The BSP's SMT sibling inherits the working map,
	 * explaining why the previous build checked in APIC 1 only.
	 */
	MTRR_FIX_64K_00000,
	MTRR_FIX_16K_80000,
	MTRR_FIX_16K_A0000,
	MTRR_FIX_4K_C0000,
	MTRR_FIX_4K_C8000,
	MTRR_FIX_4K_D0000,
	MTRR_FIX_4K_D8000,
	MTRR_FIX_4K_E0000,
	MTRR_FIX_4K_E8000,
	MTRR_FIX_4K_F0000,
	MTRR_FIX_4K_F8000,
	/* Close the RdDram/WrDram modification window after copying the fixed map. */
	SYSCFG_MSR,
};

static uint8_t saved[VERMEER_AP_STUB_SIZE];
static bool stub_installed;

struct stub_msr {
	uint32_t msr;
	uint32_t lo;
	uint32_t hi;
} __packed;

static void install_stub(void)
{
	uint8_t *stub = (void *)(uintptr_t)STUB_ADDR;
	struct stub_msr *table = (void *)(stub + AP_STUB_MSR_TABLE);
	const msr_t original_syscfg = rdmsr(SYSCFG_MSR);
	msr_t exposed_syscfg = original_syscfg;

	_Static_assert(ARRAY_SIZE(ap_sync_msrs) <= AP_STUB_MSR_MAX, "too many MSRs");
	_Static_assert(AP_STUB_MSR_TABLE + AP_STUB_MSR_MAX * sizeof(struct stub_msr)
		       <= AP_STUB_CODE, "AP MSR table overlaps code");

	memcpy(saved, stub, VERMEER_AP_STUB_SIZE);
	memcpy(stub, vermeer_ap_stub, VERMEER_AP_STUB_SIZE);

	/* RdDram/WrDram bits are masked on reads unless modification is enabled. */
	exposed_syscfg.lo |= SYSCFG_MSR_MtrrFixDramModEn;
	wrmsr(SYSCFG_MSR, exposed_syscfg);

	for (size_t i = 0; i < ARRAY_SIZE(ap_sync_msrs); i++) {
		msr_t msr = rdmsr(ap_sync_msrs[i]);

		/* First open the AP's modification window, then close it at the end. */
		if (ap_sync_msrs[i] == SYSCFG_MSR) {
			msr = original_syscfg;
			if (i == 0)
				msr.lo |= SYSCFG_MSR_MtrrFixDramModEn;
			else
				msr.lo &= ~SYSCFG_MSR_MtrrFixDramModEn;
		}

		table[i].msr = ap_sync_msrs[i];
		table[i].lo = msr.lo;
		table[i].hi = msr.hi;
		printk(BIOS_DEBUG, "Vermeer: AP MSR 0x%08x = 0x%08x_%08x\n",
		       table[i].msr, msr.hi, msr.lo);
	}
	wrmsr(SYSCFG_MSR, original_syscfg);
	write16(stub + AP_STUB_MSR_COUNT, ARRAY_SIZE(ap_sync_msrs));
	write16(stub + AP_STUB_COUNTER, 0);
	write16(stub + AP_STUB_GO, 0);

	wbinvd();
	stub_installed = true;
}

static void remove_stub(void *unused)
{
	if (!stub_installed)
		return;
	memcpy((void *)(uintptr_t)STUB_ADDR, saved, VERMEER_AP_STUB_SIZE);
	wbinvd();
	stub_installed = false;
	printk(BIOS_DEBUG, "Vermeer: AP reset-vector stub removed\n");
}
/* After MP init, which runs while initializing the CPU cluster in BS_DEV_INIT */
BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_ENTRY, remove_stub, NULL);

static unsigned int aps_released;

enum cb_err vermeer_start_aps(int ap_count)
{
	const uint16_t waiting = read16((void *)(uintptr_t)(STUB_ADDR + AP_STUB_COUNTER));

	if (!stub_installed) {
		printk(BIOS_ERR, "Vermeer: APs were not released, cannot start them\n");
		return CB_ERR;
	}
	printk(BIOS_DEBUG, "Vermeer: %u APs waiting in the stub, %d expected; sending them to "
	       "the SIPI vector\n", waiting, ap_count);
	if (waiting < ap_count)
		printk(BIOS_WARNING, "Vermeer: only %u of %d APs are waiting\n", waiting, ap_count);

	write16((void *)(uintptr_t)(STUB_ADDR + AP_STUB_GO), 1);
	wbinvd();
	return CB_SUCCESS;
}

void vermeer_release_aps(void)
{
	const uint16_t *counter = (void *)(uintptr_t)(STUB_ADDR + AP_STUB_COUNTER);
	unsigned int expected = 0;
	struct stopwatch sw;

	/* This map needs seven variable ranges plus one temporary ROM range. */
	if (CONFIG(VERMEER_CCX_MASKED_ONLY) && cpuid_eax(1) == 0x00a20f12 &&
	    get_top_of_mem_below_4gb() == 0xc0000000 &&
	    get_top_of_mem_above_4gb() == 0x440000000ULL &&
	    get_var_mtrr_count() >= 8) {
		msr_t syscfg = rdmsr(SYSCFG_MSR);

		disable_cache();
		syscfg.lo &= ~SYSCFG_MSR_TOM2WB;
		wrmsr(SYSCFG_MSR, syscfg);
		enable_cache();
	}

	install_stub();

	for (unsigned int ccd = 0; ccd < MAX_CCDS; ccd++) {
		const uint32_t base = SMUPWR_BASE(ccd);
		const uint32_t cfg = smn_read32(base + SMUPWR_THREAD_CFG);
		const uint32_t core_en = smn_read32(base + SMUPWR_CORE_EN) & 0xff;
		const uint32_t en = smn_read32(base + SMUPWR_THREAD_EN);

		if (cfg == 0 || cfg == 0xffffffff || core_en == 0)
			continue;

		printk(BIOS_DEBUG, "Vermeer CCD%u: die id 0x%x thread cfg 0x%08x "
		       "core en 0x%08x thread en 0x%08x\n", ccd,
		       smn_read32(base + SMUPWR_CCD_DIE_ID), cfg, core_en, en);

		/* Zen 3: one complex per CCD; logical threads are numbered densely. */
		const unsigned int threads = (cfg & THREAD_CFG_SMT_1T) ? 1 : 2;
		const unsigned int cores = __builtin_popcount(core_en);
		const uint32_t want = (1u << (cores * threads)) - 1;
		uint32_t new_bits = want & ~en;

		/* The BSP (CCD 0, thread 0) is running but its bit reads as 0 */
		if (ccd == 0)
			new_bits &= ~1u;

		expected += __builtin_popcount(new_bits);
		if (new_bits)
			smn_write32(base + SMUPWR_THREAD_EN, en | new_bits);
	}

	stopwatch_init_msecs_expire(&sw, 500);
	while (read16(counter) < expected && !stopwatch_expired(&sw))
		udelay(10);

	aps_released = read16(counter);
	printk(BIOS_INFO, "Vermeer: %u of %u APs released into the reset-vector stub (%lld us)\n",
	       aps_released, expected, stopwatch_duration_usecs(&sw));

	for (unsigned int ccd = 0; ccd < MAX_CCDS; ccd++) {
		const uint32_t base = SMUPWR_BASE(ccd);
		const uint32_t cfg = smn_read32(base + SMUPWR_THREAD_CFG);
		if (cfg == 0 || cfg == 0xffffffff)
			continue;
		printk(BIOS_DEBUG, "Vermeer CCD%u: thread en now 0x%08x\n", ccd,
		       smn_read32(base + SMUPWR_THREAD_EN));
	}
}
