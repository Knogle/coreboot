/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * VERMEER_SMI_TRACE ramstage side: fire one no-op software SMI (APMC 0x00) just
 * before the payload and log what the FCH and the SMM handler did. Lines start with
 * "Vermeer SMI test:".
 */

#include <amdblocks/acpimmio.h>
#include <arch/io.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/x86/msr.h>
#include <cpu/x86/smm.h>
#include <delay.h>
#include <cpu/x86/lapic.h>
#include <amdblocks/smn.h>
#include <device/pci_ops.h>
#include <soc/smi.h>
#include <soc/southbridge.h>
#include <types.h>

static uint8_t cmos2(uint8_t idx)
{
	outb(idx, 0x72);
	return inb(0x73);
}

static msr_t saved_pmc_control, saved_pmc_counter;
static bool pmc_saved;

static void dump(const char *when)
{
	printk(BIOS_NOTICE, "Vermeer SMI test: %s: count %u apmc %02x src %02x | sts %08x %08x %08x "
	       "%08x %08x ptr %04x trig0 %08x ctl0-3 %08x %08x %08x %08x | SMI_CMD port %04x "
	       "SMM_BASE %08x SMM_ADDR %08x SMM_MASK %08x HWCR %08x ctl4 %08x\n", when,
	       cmos2(0xe0), cmos2(0xe1), cmos2(0xe2),
	       smi_read32(SMI_REG_SMISTS0), smi_read32(SMI_REG_SMISTS1),
	       smi_read32(SMI_REG_SMISTS2), smi_read32(SMI_REG_SMISTS3),
	       smi_read32(SMI_REG_SMISTS4), smi_read16(SMI_REG_POINTER),
	       smi_read32(SMI_REG_SMITRIG0), smi_read32(SMI_REG_CONTROL0),
	       smi_read32(SMI_REG_CONTROL1), smi_read32(SMI_REG_CONTROL2),
	       smi_read32(SMI_REG_CONTROL3), pm_read16(PM_ACPI_SMI_CMD),
	       rdmsr(0xc0010111).lo, rdmsr(0xc0010112).lo, rdmsr(0xc0010113).lo,
	       rdmsr(0xc0010015).lo, smi_read32(0xb0));
}

static void fire(const char *what)
{
	const uint8_t n = cmos2(0xe0);
	outb(APM_CNT_NOOP_SMI, APM_CNT);
	mdelay(2);
	dump(what);
	printk(cmos2(0xe0) != n ? BIOS_INFO : BIOS_ERR, "Vermeer SMI test: %s -> %s\n", what,
	       cmos2(0xe0) != n ? "software SMI reached the SMM C handler"
				 : "software SMI did NOT reach the SMM C handler");
}

static void smi_selftest(void *unused)
{
	/*
	 * Observe only. Clearing the stuck status, setting EOS and firing a second
	 * SMI (smidbg-2026-11-05) left timer IRQ0 unable to reach the CPU through
	 * the IR IOAPIC: Linux 7.2.15 panicked "timer doesn't work through
	 * Interrupt-remapped IO-APIC" (2026-11-06 00:04), while the same kernel
	 * booted on the image without the second SMI.
	 */
	dump("before payload (count since boot)");
	printk(BIOS_NOTICE, "Vermeer SMI test: BSP PMC 'SMIs received' = %llu (PERF_CTL0 %08x)\n",
	       (unsigned long long)rdmsr(0xc0010201).raw, rdmsr(0xc0010200).lo);
	/* Do not hand Linux an enabled diagnostic counter. */
	if (pmc_saved) {
		wrmsr(0xc0010200, (msr_t){ .raw = 0 });
		wrmsr(0xc0010201, saved_pmc_counter);
		wrmsr(0xc0010200, saved_pmc_control);
		pmc_saved = false;
	}
	printk(cmos2(0xe0) ? BIOS_INFO : BIOS_ERR, "Vermeer SMI test: the SMMINFO SMI %s the "
	       "SMM C handler\n", cmos2(0xe0) ? "reached" : "did NOT reach");
	if (0)
		fire("unused");

	/* LAPIC self-SMI test (smi3-2026-11-06): handler ran, PMC counted, so the
	   CPU side of SMM works. Removed: it re-arms the FCH and Linux then panics. */
}

BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_ENTRY, smi_selftest, NULL);

/* Zero the SMM-side counter before SMM is set up (it is in battery-backed CMOS). */
static void smi_count_reset(void *unused)
{
	outb(0xe0, 0x72);
	outb(0, 0x73);
	/*
	 * Zen core PMC event 0x2B "SMIs received" on the BSP's counter 0 (PERF_CTL0
	 * C0010200 / PERF_CTR0 C0010201): tells a CPU that never gets the SMI apart
	 * from one that enters SMM and leaves before the C handler.
	 */
	saved_pmc_control = rdmsr(0xc0010200);
	saved_pmc_counter = rdmsr(0xc0010201);
	pmc_saved = true;
	wrmsr(0xc0010200, (msr_t){ .raw = 0 });
	wrmsr(0xc0010201, (msr_t){ .raw = 0 });
	wrmsr(0xc0010200, (msr_t){ .raw = 0x2b | (3 << 16) | (1 << 22) });
}

BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, smi_count_reset, NULL);

/* Chip initialization programs the FCH. Prepare SMI delivery after that,
 * immediately before CPU MP initialization sends its first SMMINFO command. */
static void smi_prepare_fch(void *unused)
{

	/*
	 * Root complex 00:00.0 config 0x4c (SMN 0x13e0004c): stock FchHuashanSmmInit
	 * writes 00800010 (emulated stock boot; stock OS read-back 00800010). coreboot
	 * left it 0, and the cores never received an FCH SMI (PMC 0x2B stayed 0,
	 * 2026-11-06 00:27 boot).
	 */
	if (CONFIG(VERMEER_IOHC_SMI_ENABLE)) {
		const pci_devfn_t rc = PCI_DEV(0, 0, 0);
		const uint32_t before = pci_s_read_config32(rc, 0x4c);
		pci_s_write_config32(rc, 0x4c, before | 0x00800010);
		printk(BIOS_INFO, "Vermeer SMI: 00:00.0[4c] %08x -> %08x (stock 00800010)\n",
		       before, pci_s_read_config32(rc, 0x4c));
	}

	/*
	 * Stock AmdSmmControl (emulated stock DXE, write n 64284): SMITRIG0 = 10000000,
	 * i.e. only EOS set and bits 0..27 cleared. coreboot's global_smi_enable() only
	 * clears bit 31 and sets EOS, which left 0fffffff (bit 25 is the PSP SMI
	 * trigger) and the cores never received an SMI.
	 */
	if (CONFIG(VERMEER_IOHC_SMI_ENABLE)) {
		/* Two more IOHC values stock AmdNbioBaseSspPei writes that differ here. */
		static const struct { uint32_t reg, val; } iohc[] = {
			{ 0x13e10020, 0x00000001 },	/* reset 2; Oxide: IOHC::REFCLK_MODE */
			{ 0x13e20814, 0x00000019 },	/* live 00190019 */
		};
		for (size_t i = 0; i < ARRAY_SIZE(iohc); i++) {
			const uint32_t b = smn_read32(iohc[i].reg);
			smn_write32(iohc[i].reg, iohc[i].val);
			printk(BIOS_INFO, "Vermeer SMI: IOHC %08x %08x -> %08x (stock %08x)\n",
			       iohc[i].reg, b, smn_read32(iohc[i].reg), iohc[i].val);
		}
	}

	if (CONFIG(VERMEER_FCH_PM_STOCK_SMM)) {
		/*
		 * FCH PM bytes stock writes and coreboot does not (emulated stock boot):
		 * FchHuashanPei 0x08 |= 14 and 0x0a |= 10; FchHuashanDxe 0x76/0x77/0xba/0xbc;
		 * FchHuashanSmmInit 0x70 = 01, 0xbb = 00, 0xed = 00, 0x77 = 09, 0xd3 = 00.
		 * Stock final PM 0x0b is 02 (FORCE_STPCLK_RETRY, bit 24, clear); ours 03.
		 */
		static const struct { uint8_t reg, and, or; } pm[] = {
			{ 0x08, 0xff, 0x14 }, { 0x0a, 0xff, 0x10 }, { 0x0b, 0xfe, 0x00 },
			{ 0x76, 0x00, 0x06 }, { 0xba, 0x00, 0x09 }, { 0xbc, 0x00, 0x02 },
			{ 0x70, 0x00, 0x01 }, { 0xbb, 0x00, 0x00 }, { 0xed, 0x00, 0x00 },
			{ 0x77, 0x00, 0x09 }, { 0xd3, 0x00, 0x00 },
		};
		for (size_t i = 0; i < ARRAY_SIZE(pm); i++) {
			const uint8_t b = pm_read8(pm[i].reg);
			pm_write8(pm[i].reg, (b & pm[i].and) | pm[i].or);
			printk(BIOS_INFO, "Vermeer SMI: PM %02x %02x -> %02x\n", pm[i].reg, b,
			       pm_read8(pm[i].reg));
		}
	}

	if (CONFIG(VERMEER_IOHC_SMI_EOI)) {
		smn_write32(0x13e10120, 1);	/* IOHC_INTR_EOI: SMI EOI, write-only */
		printk(BIOS_INFO, "Vermeer SMI: IOHC_INTR_EOI SMI EOI sent before the first SMI\n");
	}

	if (CONFIG(VERMEER_FCH_SMITRIG_STOCK)) {
		const uint32_t before = smi_read32(SMI_REG_SMITRIG0);
		smi_write32(SMI_REG_SMITRIG0, 0x10000000);
		printk(BIOS_INFO, "Vermeer SMI: SMITRIG0 %08x -> %08x (stock AmdSmmControl 10000000)\n",
		       before, smi_read32(SMI_REG_SMITRIG0));
	}
	printk(BIOS_NOTICE, "Vermeer SMI prep: PM08=%08x PM70=%02x PM76=%02x PM77=%02x "
	       "trig0=%08x ctl4=%08x\n", pm_read32(0x08), pm_read8(0x70),
	       pm_read8(0x76), pm_read8(0x77), smi_read32(SMI_REG_SMITRIG0),
	       smi_read32(0xb0));
}

BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_ENTRY, smi_prepare_fch, NULL);
