/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef AMD_VERMEER_AP_STUB_H
#define AMD_VERMEER_AP_STUB_H

/* Layout of the AP reset-vector stub (ap_stub.S), offsets from its start */
#define VERMEER_AP_STUB_SIZE	0x400
#define AP_STUB_COUNTER		0x000	/* u16, incremented by each AP */
#define AP_STUB_MSR_COUNT	0x004	/* u16 */
#define AP_STUB_GO		0x008	/* u16, set by the BSP to send the APs to coreboot */
#define AP_STUB_MSR_TABLE	0x010	/* struct { u32 msr, lo, hi; } [AP_STUB_MSR_MAX] */
#define AP_STUB_MSR_MAX		32
#define AP_STUB_CODE		0x200

#endif /* AMD_VERMEER_AP_STUB_H */
