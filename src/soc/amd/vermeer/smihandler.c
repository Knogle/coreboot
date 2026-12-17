/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <amdblocks/smm.h>
#include <amdblocks/smu.h>
#include <soc/smu.h>
#include <types.h>

/* Tell the SMU to get the USB controllers ready for S3 */
void soc_smi_usb_s3_entry(void)
{
	struct smu_payload msg = { 0 };

	send_smu_message(SMC_MSG_USBS3ENTRY, &msg);
}

#if CONFIG(VERMEER_SMI_TRACE) || CONFIG(VERMEER_IOHC_SMI_EOI)
#include <arch/io.h>
#include <amdblocks/acpimmio.h>
#include <soc/smi.h>
#include <cpu/x86/smm.h>

/*
 * SMI trace (2026-11-05): software SMIs from the OS and from edk2's SMMSTORE never
 * seemed to reach SMM. Every SMI that gets as far as the C handler bumps CMOS bank 2
 * 0xe0 and records the APMC byte (0xe1) and SMI source pointer (0xe2), readable from
 * Linux through /dev/port 0x72/0x73 without UART or /dev/mem.
 */
#include <device/pci_ops.h>

/*
 * IOHC::IOHC_INTR_EOI (Oxide Milan iohc.h: IOHC offset 0x10120, write-only, bit 0 =
 * SMI EOI). The IOHC holds further FCH SMIs until the handler EOIs the last one.
 * Through the root complex SMN index/data pair, restoring the OS's index.
 */
#define IOHC_INTR_EOI_SMN	0x13e10120

static void iohc_smi_eoi(void)
{
	const pci_devfn_t rc = PCI_DEV(0, 0, 0);
	const uint32_t idx = pci_s_read_config32(rc, 0x60);
	pci_s_write_config32(rc, 0x60, IOHC_INTR_EOI_SMN);
	pci_s_write_config32(rc, 0x64, 1);
	pci_s_write_config32(rc, 0x60, idx);
}

void northbridge_smi_handler(void)
{
	if (CONFIG(VERMEER_IOHC_SMI_EOI))
		iohc_smi_eoi();
	if (!CONFIG(VERMEER_SMI_TRACE))
		return;
	outb(0xe0, 0x72);
	const uint8_t n = inb(0x73);
	outb(0xe0, 0x72);
	outb(n + 1, 0x73);
	outb(0xe1, 0x72);
	outb(inb(APM_CNT), 0x73);
	outb(0xe2, 0x72);
	outb((uint8_t)smi_read16(SMI_REG_POINTER), 0x73);
}
#endif
