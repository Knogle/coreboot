/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef AMD_VERMEER_CPU_H
#define AMD_VERMEER_CPU_H

/* Ryzen 5000 desktop (Vermeer, CPUID 00A20F10/00A20F12) */
#define VERMEER_B0_CPUID	CPUID_FROM_FMS(0x19, 0x21, 0)

/* Release the APs from reset (SMU::PWR::THREAD_ENABLE) so that INIT/SIPI works */
void vermeer_release_aps(void);
/* mp_ops.start_aps: send the released APs to coreboot's SIPI vector */
enum cb_err vermeer_start_aps(int ap_count);

/* Runs on every thread after amd_cpu_init(). Must not use the console or heap. */
void vermeer_core_policy(void);

#endif /* AMD_VERMEER_CPU_H */
