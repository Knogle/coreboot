/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Memory overclocking through AMD's own mechanism, as MSI's 1.J5 firmware uses it.
 * Recovered from the Vermeer ABL (21.9.27.1) in the 1.J5 image:
 *
 *  - ABL trains DRAM from the APCB before x86 runs. Settings reach it by rewriting
 *    the APCB in flash and resetting.
 *  - ABL only uses that APCB while CMOS (ports 0x72/0x73) bytes 6 and 7 hold 5A A5.
 *    Otherwise it loads the default copy and writes 55 55 there.
 *  - CMOS byte 5 is ABL's count of failed trainings. It adds one per failure and
 *    resets; at 10 (APCB token e5325c7b) it clears bytes 6 and 7, which loads the
 *    defaults on the next boot. The firmware presets the count to 10 minus the
 *    number of attempts it allows.
 *  - With the Overclock token set, ABL writes CMOS byte 0xd0 to the NCT3933 (SMBus
 *    0x13, OUT3) before training, and 0 otherwise (APCB MEMG type 0x33). That DAC
 *    offsets the DRAM regulator: 0 is 1.21 V, 0x80 | n adds n * 10 mV.
 *
 * So ABL does the retries and the fall back to defaults. This file arms it, notices
 * when it gave up, and then stays at stock until a memory setting changes. A boot
 * that trains but never reaches the payload is counted here and treated the same.
 */

#include <amdblocks/acpimmio.h>
#include <amdblocks/reset.h>
#include <amdblocks/smbus.h>
#include <amdblocks/smn.h>
#include <arch/io.h>
#include <boot_device.h>
#include <bootstate.h>
#include <cbfs.h>
#include <cbmem.h>
#include <commonlib/region.h>
#include <device/smbus_host.h>
#include <console/console.h>
#include <option.h>
#include <string.h>
#include <types.h>

#include "apcb_edit.h"
#include "ram_oc.h"
#include "setup.h"

/* Primary timings, from analysis/aod-apcb-token-map-1J5.json. The saved 3733 profile
 * stores the same raw values these tokens take (CL20 -> 0x14), so a preset's numbers
 * are written straight through. */
#define TOKEN_TCL		0xb2d12c4e
#define TOKEN_TRCDRD		0xb22e12f7
#define TOKEN_TRCDWR		0xb3840f07
#define TOKEN_TRP		0xa2d655c8
#define TOKEN_TRAS		0x03e98a84
#define TOKEN_TRC		0x5b082a2b
#define TOKEN_TRC_CTRL		0xbbc7849a

static const struct ram_preset ram_presets[] = {
#include "ram_presets.inc"
};


#define CMOS2_INDEX		0x72
#define CMOS2_DATA		0x73
#define CMOS_ABL_FAILS		0x05	/* ABL's failed-training count */
#define CMOS_ABL_SIG0		0x06	/* 0x5a: ABL may use the APCB in flash */
#define CMOS_ABL_SIG1		0x07	/* 0xa5 */
#define CMOS_ABL_RESTORE		0x0d	/* ABL's memory context restore flags */
#define  ABL_RESTORE_BOOT_FAIL	0x01	/* Set by ABL before a restore, cleared by a good boot */
#define  ABL_RESTORE_DISCARD	0x02	/* Firmware asks for full training */
#define  ABL_RESTORE_APOB_SAVED	0x04	/* The APOB copy in flash matches this boot's training */
#define CMOS_ABL_DRAM_DAC	0xd0	/* ABL writes this to the NCT3933 before training */
#define CMOS_FALLBACK		0xe9	/* FALLBACK_MAGIC while running stock after a failure */
#define CMOS_ATTEMPTS		0xea	/* Boots started that have not reached the payload */
#define CMOS_RESETS		0xeb	/* Resets asked for since the last payload */
#define CMOS_WRITES		0xec	/* APCB writes since the last payload */
#define CMOS_FAILED_HASH	0xed	/* Settings that failed, see settings_hash() */
#define CMOS_ARMED_HASH		0xee	/* Settings ABL was last armed with, 0 for none */
#define FALLBACK_MAGIC		0x5a
#define ABL_FAIL_LIMIT		10
#define MAX_RESETS		3
#define MAX_WRITES		2

#define UMC0_MEMCLK		0x50200
#define UMC_RATIO_MASK		0x7f

#define NCT3933_DRAM		0x13
#define NCT3933_OUT3		3
#define DRAM_DEFAULT_MV		1210	/* From the board's feedback resistors; MSI uses the same */
#define DRAM_STEP_MV		10
#define DRAM_MIN_MV		1100	/* Limits are this menu's; MSI allows 800-2000 */
#define DRAM_MAX_MV		1550

static uint8_t cmos2_read(uint8_t index)
{
	outb(index, CMOS2_INDEX);
	return inb(CMOS2_DATA);
}

static void cmos2_write(uint8_t index, uint8_t value)
{
	outb(index, CMOS2_INDEX);
	outb(value, CMOS2_DATA);
}

static bool fallback_active(void)
{
	return cmos2_read(CMOS_FALLBACK) == FALLBACK_MAGIC;
}

static bool abl_signature_ok(void)
{
	return cmos2_read(CMOS_ABL_SIG0) == 0x5a && cmos2_read(CMOS_ABL_SIG1) == 0xa5;
}

/* 1-based, like the menu option; NULL means no preset is chosen. */
static const struct ram_preset *selected_preset(void)
{
	const unsigned int chosen = get_uint_option(OPT_RAM_TRYIT, 0);

	if (chosen == 0 || chosen > ARRAY_SIZE(ram_presets))
		return NULL;
	return &ram_presets[chosen - 1];
}

/* The menu's choice, whether or not it is in effect. */
static unsigned int chosen_profile(void)
{
	const unsigned int chosen = get_uint_option(OPT_RAM_PROFILE, RAM_PROFILE_KEEP);

	if (chosen == RAM_PROFILE_TRYIT && !selected_preset())
		return RAM_PROFILE_KEEP;
	if (chosen != RAM_PROFILE_STOCK && chosen != RAM_PROFILE_SAVED &&
	    chosen != RAM_PROFILE_MANUAL && chosen != RAM_PROFILE_TRYIT)
		return RAM_PROFILE_KEEP;
	return chosen;
}

/* Failed trainings ABL may see before it loads the defaults: the first try plus retries. */
static unsigned int allowed_attempts(void)
{
	unsigned int count = get_uint_option(OPT_RAM_RETRY, 1) ?
			     get_uint_option(OPT_RAM_RETRY_COUNT, 1) : 0;

	if (count > 5)
		count = 5;
	return count + 1;
}

#if ENV_SEPARATE_ROMSTAGE

static void ram_oc_romstage(int is_recovery)
{
	const unsigned int profile = chosen_profile();
	const unsigned int ratio = smn_read32(UMC0_MEMCLK) & UMC_RATIO_MASK;
	const int dac = do_smbus_read_byte((uintptr_t)acpimmio_smbus, NCT3933_DRAM, NCT3933_OUT3);

	printk(BIOS_NOTICE, "RAM: profile %u%s, clock ratio %#x, DRAM DAC %#x, CMOS fails %u "
	       "sig %02x%02x volt %#x, attempts %u resets %u armed %#x restore %#x\n", profile,
	       fallback_active() ? " (fallback to stock)" : "", ratio, dac,
	       cmos2_read(CMOS_ABL_FAILS), cmos2_read(CMOS_ABL_SIG0), cmos2_read(CMOS_ABL_SIG1),
	       cmos2_read(CMOS_ABL_DRAM_DAC), cmos2_read(CMOS_ATTEMPTS),
	       cmos2_read(CMOS_RESETS), cmos2_read(CMOS_ARMED_HASH),
	       cmos2_read(CMOS_ABL_RESTORE));

	if (profile == RAM_PROFILE_KEEP || profile == RAM_PROFILE_STOCK || fallback_active() ||
	    !cmos2_read(CMOS_ARMED_HASH))
		return;

	/* An armed overclock: count boots that do not reach the payload. */
	const uint8_t attempts = cmos2_read(CMOS_ATTEMPTS) + 1;

	if (attempts > allowed_attempts()) {
		printk(BIOS_ERR, "RAM: %u boots did not finish. Going back to stock settings.\n",
		       attempts - 1);
		cmos2_write(CMOS_FALLBACK, FALLBACK_MAGIC);
		cmos2_write(CMOS_FAILED_HASH, cmos2_read(CMOS_ARMED_HASH));
		cmos2_write(CMOS_ATTEMPTS, 0);
		return;
	}
	cmos2_write(CMOS_ATTEMPTS, attempts);

	/* ABL sets the voltage before training. If it did not, at least run on it. */
	const uint8_t wanted = cmos2_read(CMOS_ABL_DRAM_DAC);
	if (abl_signature_ok() && dac >= 0 && dac != wanted) {
		printk(BIOS_WARNING, "RAM: ABL left the DRAM DAC at %#x, setting %#x\n", dac, wanted);
		do_smbus_write_byte((uintptr_t)acpimmio_smbus, NCT3933_DRAM, NCT3933_OUT3, wanted);
	}
}
CBMEM_CREATION_HOOK(ram_oc_romstage);

#endif /* ENV_SEPARATE_ROMSTAGE */

#if ENV_RAMSTAGE

/*
 * do_warm_reset() is a cold reset on this SoC (no SOC_AMD_SUPPORTS_WARM_RESET). ABL
 * trains again after either kind; this one is quicker.
 */
static void __noreturn ram_warm_reset(void)
{
	dcache_clean_all();
	cf9_reset_prepare();
	pm_write16(PWR_RESET_CFG, pm_read16(PWR_RESET_CFG) & ~TOGGLE_ALL_PWR_GOOD);
	outb(RST_CPU | SYS_RST, RST_CNT);
	halt();
}

/* MSI's encoding: 0 is no offset, 0x80 | n raises by n steps, n lowers by n steps. */
static uint8_t dram_mv_to_reg(unsigned int mv)
{
	if (mv < DRAM_MIN_MV)
		mv = DRAM_MIN_MV;
	if (mv > DRAM_MAX_MV)
		mv = DRAM_MAX_MV;
	if (mv >= DRAM_DEFAULT_MV) {
		const unsigned int steps = (mv - DRAM_DEFAULT_MV) / DRAM_STEP_MV;
		return steps ? 0x80 | steps : 0;
	}
	return (DRAM_DEFAULT_MV - mv) / DRAM_STEP_MV;
}

static const struct ram_token ram_tokens[] = {
#include "ram_tokens.inc"
};

/* Applies one MSI preset to a copy of the saved APCB. tRCD is written to both the
 * read and write tokens and tRC's Ctrl token is enabled, as MSI's setup does. */
static bool apply_preset(uint8_t *apcb)
{
	const struct ram_preset *p = selected_preset();

	if (!p)
		return false;

	if (apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_MEM_CLOCK, 1, p->clock) ||
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_TCL, 1, p->tcl) ||
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_TRCDRD, 1, p->trcd) ||
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_TRCDWR, 1, p->trcd) ||
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_TRP, 1, p->trp) ||
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_TRAS, 1, p->tras) ||
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_TRC, 1, p->trc) ||
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_TRC_CTRL, 1, 1))
		return false;

	printk(BIOS_NOTICE, "RAM: preset %s -> clock %#x, %u-%u-%u-%u, tRC %u\n",
	       p->name, p->clock, p->tcl, p->trcd, p->trp, p->tras, p->trc);
	return true;
}

static bool apply_manual(uint8_t *apcb)
{
	for (size_t i = 0; i < ARRAY_SIZE(ram_tokens); i++) {
		const struct ram_token *t = &ram_tokens[i];
		const unsigned int value = get_uint_option(t->option, t->keep);

		if (value == t->keep)
			continue;
		if (apcb_set_token(apcb, APCB_FLASH_SIZE, t->id, t->width, value))
			return false;
		if (t->control && apcb_set_token(apcb, APCB_FLASH_SIZE, t->control, 1, 1))
			return false;
	}

	const unsigned int uclk = get_uint_option(OPT_RAM_UCLK, 0);
	if ((uclk == 1 || uclk == 2) &&
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_UCLK_DIV1, 1, uclk - 1))
		return false;

	const unsigned int vddg_mv = get_uint_option(OPT_VDDG_MV, 0);
	if (vddg_mv >= 700 && vddg_mv <= 1150 &&
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_VDDG_MV, 2, vddg_mv))
		return false;

	const unsigned int soc_mv = get_uint_option(OPT_SOC_MV, 0);
	if (soc_mv >= 900 && soc_mv <= 1200 &&
	    apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_SOC_VID, 1, (1550 - soc_mv) * 100 / 625))
		return false;
	return true;
}

static bool smt_off(void)
{
	return get_uint_option(OPT_SMT_OFF, 0);
}

/* Returns false if the image could not be built, which leaves flash alone. */
static bool build_apcb(uint8_t *apcb, unsigned int profile)
{
	const char *name = profile == RAM_PROFILE_STOCK ? "apcb_stock.bin" : "apcb_saved.bin";
	size_t size = 0;
	const void *blob = cbfs_map(name, &size);

	if (!blob || size != APCB_FLASH_SIZE) {
		printk(BIOS_ERR, "RAM: %s missing from CBFS\n", name);
		return false;
	}
	memcpy(apcb, blob, APCB_FLASH_SIZE);
	cbfs_unmap((void *)blob);

	/* Not a memory setting, but it reaches ABL the same way. */
	if (smt_off() && apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_SMT_CONTROL, 1, 0))
		return false;
	if (profile == RAM_PROFILE_STOCK)
		return apcb_checksum_ok(apcb, APCB_FLASH_SIZE);
	if (profile == RAM_PROFILE_TRYIT && !apply_preset(apcb))
		return false;
	if (profile == RAM_PROFILE_MANUAL && !apply_manual(apcb))
		return false;
	/* ABL applies the timings and the DRAM voltage only with this set. */
	if (apcb_set_token(apcb, APCB_FLASH_SIZE, TOKEN_OVERCLOCK, 1, 1))
		return false;
	return apcb_checksum_ok(apcb, APCB_FLASH_SIZE);
}

static uint8_t dram_dac_for(unsigned int profile)
{
	const struct ram_preset *preset = selected_preset();

	if (profile == RAM_PROFILE_STOCK)
		return 0;
	if (profile == RAM_PROFILE_TRYIT && preset)
		return dram_mv_to_reg(preset->dram_mv);
	return dram_mv_to_reg(get_uint_option(OPT_DRAM_MV, RAM_SAVED_DRAM_MV));
}

/* Identifies one set of memory settings. Never 0, which means "none". */
static uint8_t settings_hash(const uint8_t *apcb, uint8_t dac)
{
	uint8_t h = 0x5a ^ dac;

	for (size_t i = 0; i < APCB_FLASH_SIZE; i++)
		h = (uint8_t)((h << 1) | (h >> 7)) ^ apcb[i];
	return h ? h : 1;
}

/* False if flash already holds the image or it could not be written. */
static bool write_apcb(const uint8_t *wanted)
{
	static uint8_t have[APCB_FLASH_SIZE];
	const struct region_device *rw = boot_device_rw();

	if (!rw || rdev_readat(rw, have, APCB_FLASH_OFFSET, sizeof(have)) != sizeof(have)) {
		printk(BIOS_ERR, "RAM: cannot read the APCB\n");
		return false;
	}
	if (!memcmp(have, wanted, sizeof(have)))
		return false;

	const uint8_t writes = cmos2_read(CMOS_WRITES);
	if (writes >= MAX_WRITES) {
		printk(BIOS_ERR, "RAM: APCB still differs after %u writes, leaving it\n", writes);
		return false;
	}
	cmos2_write(CMOS_WRITES, writes + 1);

	printk(BIOS_NOTICE, "RAM: updating the APCB at %#x\n", APCB_FLASH_OFFSET);
	if (rdev_eraseat(rw, APCB_FLASH_OFFSET, APCB_FLASH_SIZE) != APCB_FLASH_SIZE ||
	    rdev_writeat(rw, wanted, APCB_FLASH_OFFSET, APCB_FLASH_SIZE) != APCB_FLASH_SIZE) {
		printk(BIOS_ERR, "RAM: APCB write failed\n");
		return false;
	}
	if (rdev_readat(rw, have, APCB_FLASH_OFFSET, sizeof(have)) != sizeof(have) ||
	    memcmp(have, wanted, sizeof(have))) {
		printk(BIOS_ERR, "RAM: APCB read-back does not match\n");
		return false;
	}
	return true;
}

static void apply_apcb(void *unused)
{
	static uint8_t wanted[APCB_FLASH_SIZE];
	unsigned int profile = chosen_profile();
	const unsigned int ratio = smn_read32(UMC0_MEMCLK) & UMC_RATIO_MASK;
	bool reset = false;

	if (profile == RAM_PROFILE_KEEP || !build_apcb(wanted, profile))
		return;

	uint8_t dac = dram_dac_for(profile);
	const uint8_t hash = settings_hash(wanted, dac);

	if (profile != RAM_PROFILE_STOCK) {
		if (fallback_active() && cmos2_read(CMOS_FAILED_HASH) != hash) {
			printk(BIOS_NOTICE, "RAM: memory settings changed, trying again\n");
			cmos2_write(CMOS_FALLBACK, 0);
			cmos2_write(CMOS_ATTEMPTS, 0);
		} else if (!fallback_active() && cmos2_read(CMOS_ARMED_HASH) == hash &&
			   !abl_signature_ok()) {
			/* ABL was armed with exactly these settings and withdrew its signature. */
			printk(BIOS_ERR, "RAM: training failed %u times at these settings (CMOS "
			       "fails %u). Going back to stock settings.\n", allowed_attempts(),
			       cmos2_read(CMOS_ABL_FAILS));
			cmos2_write(CMOS_FALLBACK, FALLBACK_MAGIC);
			cmos2_write(CMOS_FAILED_HASH, hash);
		}
		if (fallback_active()) {
			printk(BIOS_WARNING, "RAM: these settings failed before. Staying at stock "
			       "until a memory setting changes.\n");
			profile = RAM_PROFILE_STOCK;
			dac = 0;
			if (!build_apcb(wanted, profile))
				return;
		}
	} else {
		cmos2_write(CMOS_FALLBACK, 0);
	}

	if (write_apcb(wanted))
		reset = true;

	if (profile == RAM_PROFILE_STOCK) {
		cmos2_write(CMOS_ABL_DRAM_DAC, 0);
		cmos2_write(CMOS_ARMED_HASH, 0);
		cmos2_write(CMOS_ATTEMPTS, 0);
		/* ABL reads the SMT token from this APCB only with its signature present. */
		if (smt_off()) {
			if (!abl_signature_ok()) {
				cmos2_write(CMOS_ABL_SIG0, 0x5a);
				cmos2_write(CMOS_ABL_SIG1, 0xa5);
				reset = true;
			}
			cmos2_write(CMOS_ABL_FAILS, ABL_FAIL_LIMIT - allowed_attempts());
		}
	} else {
		if (!abl_signature_ok()) {
			cmos2_write(CMOS_ABL_SIG0, 0x5a);
			cmos2_write(CMOS_ABL_SIG1, 0xa5);
			reset = true;
		}
		if (cmos2_read(CMOS_ABL_DRAM_DAC) != dac) {
			cmos2_write(CMOS_ABL_DRAM_DAC, dac);
			reset = true;
		}
		/* A boot that got here trained, so ABL gets its full count again. */
		cmos2_write(CMOS_ABL_FAILS, ABL_FAIL_LIMIT - allowed_attempts());
		cmos2_write(CMOS_ARMED_HASH, hash);
	}

	if (reset) {
		const uint8_t resets = cmos2_read(CMOS_RESETS);

		if (resets >= MAX_RESETS) {
			printk(BIOS_ERR, "RAM: %u resets without reaching the payload, "
			       "continuing as trained\n", resets);
			return;
		}
		cmos2_write(CMOS_RESETS, resets + 1);
		cmos2_write(CMOS_ATTEMPTS, 0);
		/* New settings: the saved training no longer applies. */
		cmos2_write(CMOS_ABL_RESTORE, ABL_RESTORE_DISCARD);
		printk(BIOS_NOTICE, "RAM: profile %u armed (DRAM DAC %#x, %u attempts), "
		       "resetting to train\n", profile, dac, allowed_attempts());
		ram_warm_reset();
	}

	uint32_t target = 0xff;
	apcb_get_token(wanted, APCB_FLASH_SIZE, TOKEN_MEM_CLOCK, &target);
	printk(BIOS_NOTICE, "RAM: profile %u in effect, clock ratio %#x (asked %#x), DRAM DAC "
	       "%#x\n", profile, ratio, target, dac);
}
BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, apply_apcb, NULL);

static void boot_reached_payload(void *unused)
{
	cmos2_write(CMOS_ATTEMPTS, 0);
	cmos2_write(CMOS_RESETS, 0);
	cmos2_write(CMOS_WRITES, 0);

	/*
	 * ABL (FUN_00012ffc in ABL1) restores the saved training only with APOB_SAVED set
	 * and BOOT_FAIL and DISCARD clear. The APOB copy was brought up to date at
	 * BS_POST_DEVICE, so this boot's training is what flash now holds.
	 */
	const uint8_t before = cmos2_read(CMOS_ABL_RESTORE);
	const uint8_t after = get_uint_option(OPT_FAST_BOOT, 0) ? ABL_RESTORE_APOB_SAVED : 0;

	if (before != after)
		cmos2_write(CMOS_ABL_RESTORE, after);
	printk(BIOS_NOTICE, "RAM: memory fast boot %s, restore flags %#x -> %#x\n",
	       after ? "on" : "off", before, after);
}
BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_BOOT, BS_ON_ENTRY, boot_reached_payload, NULL);

#endif /* ENV_RAMSTAGE */
