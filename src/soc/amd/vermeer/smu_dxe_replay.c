/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Replay of the MP1 messages stock 1.J5 DXE sends that coreboot does not
 * (AmdNbio*Dxe / MsiOcDxe, recorded with tools/emuc 2026-11-04), in stock order,
 * with an interrupt probe after every step to see which one (if any) makes the
 * core accept maskable interrupts / the PIT reach the 8259:
 *
 *   0x2c (0)            MsiOcDxe
 *   0x23 (0)
 *   0x05 ptr, 0x10 0x304, 0x06 ptr   PowerPlay table import + PM table address
 *                       (VERMEER_SMU_POWERPLAY; table = the stock one, dumped from
 *                       the emulated stock DXE at 0xbdc78318 on 2026-11-05)
 *   0x23 (0)
 *   0x03 (0x017ce7ff)   feature enable mask, low
 *   0x0c (0x77)
 *   0x37 (0)
 *   0x03 (0x00020000)
 *   MSR C0010074 = 0x289 on all cores
 *   0x2c (0xfefefefe)
 *   0x46 (0x101)
 *
 * Every SMU answer (response + all 6 argument registers) is printed.
 */

#include <amdblocks/smu.h>
#include <arch/io.h>
#include <cbmem.h>
#include <commonlib/endian.h>
#include <cpu/x86/cache.h>
#include <device/device.h>
#include <string.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/x86/lapic.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/msr.h>
#include <device/mmio.h>
#include <soc/irq_probe.h>
#include <soc/smu.h>
#include <types.h>

#define MSR_C0010074	0xc0010074

static uint32_t c74_mask;

static void pic_pit_dump(const char *where)
{
	/* 8259 IRR (OCW3 read IRR), IMR, and whether PIT ch0 counts */
	outb(0x0a, 0x20);
	const uint8_t irr1 = inb(0x20);
	outb(0x0a, 0xa0);
	const uint8_t irr2 = inb(0xa0);
	outb(0x00, 0x43);
	const uint16_t c1 = inb(0x40) | inb(0x40) << 8;
	outb(0x00, 0x43);
	const uint16_t c2 = inb(0x40) | inb(0x40) << 8;
	printk(BIOS_INFO, "SMU replay [%s]: 8259 irr %02x/%02x imr %02x/%02x, PIT %04x->%04x, "
	       "LAPIC svr %08x lint0 %08x lint1 %08x irr0 %08x irr1 %08x\n", where,
	       irr1, irr2, inb(0x21), inb(0xa1), c1, c2,
	       read32p(0xfee000f0), read32p(0xfee00350), read32p(0xfee00360),
	       read32p(0xfee00200), read32p(0xfee00210));
}

static void send(uint32_t msg, uint32_t arg0, const char *what)
{
	struct smu_payload p = { .msg = { arg0 } };
	const int32_t resp = send_smu_message_raw(msg, &p);
	printk(BIOS_INFO, "SMU replay: msg %02x(%08x) %s -> resp %d args %08x %08x %08x %08x %08x %08x\n",
	       msg, arg0, what, resp, p.msg[0], p.msg[1], p.msg[2], p.msg[3], p.msg[4], p.msg[5]);
	pic_pit_dump(what);
	vermeer_irq_probe(what);
}

#define PP_CBMEM_ID	0x50505442	/* "BTPP" */
#define PM_CBMEM_ID	0x504d5442	/* "BTMP" */
#define PP_BYTES	0x304
#define PP_APIC_OFFSET	0x80
#define PP_APIC_SLOTS	256

/*
 * The 0x304-byte table stock SmuV11DxeVMR builds for this board (emulated stock
 * boot, dump of 0xbdc78318 at SMU 0x05/0x10): every non-zero field below, then
 * the sorted APIC ID list. Without it the SMU's CPPC service answers PCC reads
 * with all-zero capabilities (2026-11-05 22:53 boot).
 */
static void powerplay_import(void)
{
	uint16_t apic[PP_APIC_SLOTS];
	unsigned int n = 0;

	for (struct device *d = all_devices; d; d = d->next)
		if (d->path.type == DEVICE_PATH_APIC && d->enabled && n < PP_APIC_SLOTS)
			apic[n++] = d->path.apic.apic_id;
	for (unsigned int i = 0; i < n; i++)
		for (unsigned int j = i + 1; j < n; j++)
			if (apic[j] < apic[i]) {
				const uint16_t t = apic[i];
				apic[i] = apic[j];
				apic[j] = t;
			}

	uint8_t *pp = cbmem_add(PP_CBMEM_ID, 0x1000);
	uint8_t *pm = cbmem_add(PM_CBMEM_ID, 0x4000);
	if (!n || !pp || !pm) {
		printk(BIOS_ERR, "SMU replay: PowerPlay: %u CPUs, table %p, PM table %p -> "
		       "NOT imported\n", n, pp, pm);
		return;
	}
	memset(pp, 0, 0x1000);
	memset(pm, 0, 0x4000);
	write_le32(pp + 0x14, 1000);
	write_le32(pp + 0x18, 1000);
	write_le32(pp + 0x1c, 114);
	write_le32(pp + 0x20, 168);
	write_le32(pp + 0x54, 232);
	write_le32(pp + 0x5c, 102);
	pp[0x6d] = 1;
	pp[0x6e] = 1;
	write_le16(pp + 0x7c, n);
	memset(pp + PP_APIC_OFFSET, 0xff, 2 * PP_APIC_SLOTS);
	for (unsigned int i = 0; i < n; i++)
		write_le16(pp + PP_APIC_OFFSET + 2 * i, apic[i]);
	printk(BIOS_INFO, "SMU replay: PowerPlay table %p (%u CPUs, APIC %u..%u), PM table %p\n",
	       pp, n, apic[0], apic[n - 1], pm);

	send(0x05, (uintptr_t)pp, "0x05 PowerPlay address");
	wbinvd();
	send(0x10, PP_BYTES, "0x10 PowerPlay import 0x304");
	send(0x06, (uintptr_t)pm, "0x06 PM table address");
}

static void c74_core(void *unused)
{
	msr_t m = { .lo = 0x289, .hi = 0 };
	wrmsr(MSR_C0010074, m);
	const unsigned int id = lapicid();
	if (id < 32)
		__atomic_or_fetch(&c74_mask, 1u << id, __ATOMIC_SEQ_CST);
}

static void smu_dxe_replay(void *unused)
{
	msr_t m = rdmsr(MSR_C0010074);
	printk(BIOS_INFO, "SMU replay: start, C0010074 %08x%08x\n", m.hi, m.lo);
	pic_pit_dump("start");
	vermeer_irq_probe("SMU replay start");

	send(0x2c, 0, "0x2c(0) MsiOcDxe");
	send(0x23, 0, "0x23 #1");
	if (CONFIG(VERMEER_SMU_POWERPLAY))
		powerplay_import();
	send(0x23, 0, "0x23 #2");
	send(0x03, 0x017ce7ff, "0x03 features 017ce7ff");
	send(0x0c, 0x77, "0x0c(77)");
	send(0x37, 0, "0x37(0)");
	send(0x03, 0x00020000, "0x03 features 00020000");

	if (mp_run_on_all_cpus(c74_core, NULL) != CB_SUCCESS)
		printk(BIOS_ERR, "SMU replay: mp_run_on_all_cpus failed\n");
	m = rdmsr(MSR_C0010074);
	printk(BIOS_INFO, "SMU replay: C0010074 = %08x%08x, cores %08x\n", m.hi, m.lo, c74_mask);
	pic_pit_dump("C0010074");
	vermeer_irq_probe("after C0010074=0x289");

	send(0x2c, 0xfefefefe, "0x2c(fefefefe)");
	send(0x46, 0x101, "0x46(101)");
	printk(BIOS_INFO, "SMU replay: done\n");
}

/* after the CCX table (BS_DEV_INIT exit) and the FCH IRQ setup (BS_PRE_DEVICE) */
BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_ENTRY, smu_dxe_replay, NULL);
