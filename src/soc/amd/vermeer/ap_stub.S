/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Real-mode code that a Zen 3 AP runs when it leaves reset (see ccx.c). It is copied to
 * the last VERMEER_AP_STUB_SIZE bytes of the 64 KiB reset segment, so offset X in this
 * blob is IP (0x10000 - VERMEER_AP_STUB_SIZE + X) with the reset CS base.
 *
 * The AP loads the MSRs that the BSP put in the table (SYSCFG, TOP_MEM, ... as AGESA and
 * openSIL sync them to every AP), counts itself in and waits for the BSP's go flag. It
 * then jumps to coreboot's SIPI vector, as if it had received a SIPI. INIT is never sent:
 * on Zen 3 it does not leave a released AP in wait-for-SIPI state as coreboot expects.
 */

#include <soc/ap_stub.h>

#define BASE		(0x10000 - VERMEER_AP_STUB_SIZE)

.section .rodata.vermeer_ap_stub, "a", @progbits
.code16

.global vermeer_ap_stub
vermeer_ap_stub:
	/* AP_STUB_COUNTER, AP_STUB_MSR_COUNT and AP_STUB_MSR_TABLE are filled in by the BSP */
	.fill	AP_STUB_CODE, 1, 0

	cli
	movw	%cs:(BASE + AP_STUB_MSR_COUNT), %bp
	movw	$(BASE + AP_STUB_MSR_TABLE), %si
1:	testw	%bp, %bp
	jz	2f
	movl	%cs:0(%si), %ecx
	movl	%cs:4(%si), %eax
	movl	%cs:8(%si), %edx
	wrmsr
	addw	$12, %si
	decw	%bp
	jmp	1b
2:	lock incw %cs:(BASE + AP_STUB_COUNTER)

	/*
	 * Wait for the BSP to set AP_STUB_GO, then enter coreboot's AP code the way a SIPI
	 * with vector 0x30 would: CS = 0x3000, IP = 0 (SMM_DEFAULT_BASE, checked in ccx.c).
	 */
3:	pause
	cmpw	$0, %cs:(BASE + AP_STUB_GO)
	je	3b
	ljmp	$0x3000, $0x0000

	/* Reset vector: the last 16 bytes of the segment */
	.fill	(VERMEER_AP_STUB_SIZE - 16) - (. - vermeer_ap_stub), 1, 0xf4
	jmp	vermeer_ap_stub + AP_STUB_CODE
	.fill	VERMEER_AP_STUB_SIZE - (. - vermeer_ap_stub), 1, 0xf4

.global vermeer_ap_stub_end
vermeer_ap_stub_end:
