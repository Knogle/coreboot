/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef MS7B86_RAM_OC_H
#define MS7B86_RAM_OC_H

#include <stdint.h>

#define OPT_RAM_PROFILE		"ram_profile"
#define OPT_RAM_RETRY		"ram_retry"
#define OPT_RAM_RETRY_COUNT	"ram_retry_count"
#define OPT_DRAM_MV		"dram_mv"
#define OPT_RAM_CLOCK		"ram_clock"
#define OPT_SOC_MV		"ram_soc_mv"
#define OPT_RAM_TRYIT		"ram_tryit"
#define OPT_RAM_UCLK		"ram_uclk"
#define OPT_VDDG_MV		"ram_vddg_mv"
#define OPT_SMT_OFF		"cpu_smt_off"

#define RAM_PROFILE_STOCK	0
#define RAM_PROFILE_SAVED	1
#define RAM_PROFILE_MANUAL	2
/* Default: leave the APCB in flash, the DRAM DAC and the retry CMOS bytes alone. */
#define RAM_PROFILE_KEEP	3
#define RAM_PROFILE_TRYIT	4

/* One row of tools/gen_ram_menu.py's ram_presets.inc, from MSI's Memory Try It table. */
struct ram_preset {
	const char *name;
	uint32_t clock;		/* Memory Clock Speed token value, e.g. 0x36 for DDR4-3600 */
	uint8_t tcl, trcd, trp, tras, trc;
	uint16_t dram_mv;
};

/* What MSI's setup had stored with the saved 3733 profile. */
#define RAM_SAVED_DRAM_MV	1400

#define TOKEN_SOC_VID		0x4cad640c
/* From BctBaseSmmSSP in 1.J5 (tools/bct_tokens.py, analysis/cbs-apcb-token-map-1J5.tsv). */
#define TOKEN_UCLK_DIV1		0xf0947e37	/* u8: 0 UCLK = MEMCLK / 2, 1 UCLK = MEMCLK */
#define TOKEN_VDDG_MV		0xee9f031c	/* u16, mV */
#define TOKEN_SMT_CONTROL	0xb0a37d17	/* u8: 0 disables SMT; stock never writes 1 */

struct ram_token {
	const char *option;
	uint32_t id;
	uint8_t width;
	uint32_t control;	/* Companion "Ctrl" token set to 1 along with this one, or 0. */
	uint32_t keep;		/* Option value meaning: leave the saved value alone. */
};

#endif /* MS7B86_RAM_OC_H */
