/* SPDX-License-Identifier: GPL-2.0-only */

/* Bring-up breadcrumb: CMOS bank 1 [idx] = val (clobbers %al) */
.macro ms7b86_crumb idx, val
	movb	$\idx, %al
	outb	%al, $0x72
	movb	$\val, %al
	outb	%al, $0x73
.endm

.macro mainboard_pre_c_entry
	ms7b86_crumb 0xf0, 0x10
	/*
	 * Bring-up aid: light the EZ Debug DRAM and BOOT LEDs (GPIO98/GPIO100 low) as the
	 * first thing the x86 cores do, before any C code. Enables the ACPIMMIO decode
	 * (PM 0x04 bit 1) itself, then drives the GPIOs through the GPIO bank at 0xfed81500.
	 */
	movw	$0xcd6, %dx
	movb	$0x04, %al
	outb	%al, %dx
	incw	%dx
	inb	%dx, %al
	orb	$0x02, %al
	outb	%al, %dx
	movl	$(0xfed81500 + 98 * 4), %edx
	movl	(%edx), %eax
	andl	$~(1 << 22), %eax
	orl	$(1 << 23), %eax
	movl	%eax, (%edx)
	movl	$(0xfed81500 + 100 * 4), %edx
	movl	(%edx), %eax
	andl	$~(1 << 22), %eax
	orl	$(1 << 23), %eax
	movl	%eax, (%edx)
#if CONFIG(MS7B86_EZDEBUG_HOLD)
	/* Keep the marker visible for ~3 s: ~3M writes to port 0x80 at ~1 us each. */
	movl	$3000000, %ecx
1:	outb	%al, $0x80
	loop	1b
#endif

#if CONFIG(MS7B86_PROBE_RESET)
	/*
	 * Bring-up probe: full reset through port 0xcf9 as the first thing the bootblock
	 * does. If the board reboots in a loop, the PSP did start this bootblock.
	 * Enables the 0xcf9 decode first (PM 0x00 bit 1).
	 */
	movw	$0xcd6, %dx
	movb	$0x00, %al
	outb	%al, %dx
	incw	%dx
	inb	%dx, %al
	orb	$0x02, %al
	outb	%al, %dx
	movw	$0xcf9, %dx
	movb	$0x0e, %al
	outb	%al, %dx
1:	hlt
	jmp	1b
#endif
.endm

.macro mainboard_pre_c_done
	ms7b86_crumb 0xf1, 0x11
.endm
