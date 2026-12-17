/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/ioapic.h>
#include <amdblocks/smn.h>
#include <amdblocks/smu.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/amd/mtrr.h>
#include <cpu/x86/msr.h>
#include <delay.h>
#include <device/device.h>
#include <device/mmio.h>
#include <device/pci.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <soc/iomap.h>
#include <soc/pci_windows.h>
#include <soc/smu.h>
#include <timer.h>

#include "nbif_stock_table.h"

/*
 * Stock 1.J5 GnbSetTomSSP (09e1a2fa): TOM1 is D0F0 PCI configuration
 * register 0x90, NOT SMN 0x13b00090 (that address is from Genoa openSIL).
 * TOM2/TOM3 use D0F0 b8/bc with the full index plus RBIndex*0x100000. Its accessor at
 * 09e1a853 does not strip bit 28 or access D18F3. Do not treat zero-filled
 * reads from unrelated config registers as discovery of another SMN path.
 */
#define NB_LOWER_TOP_OF_DRAM2 (VERMEER_IOHC_MISC_SMN_BASE + 0x64)
#define NB_UPPER_TOP_OF_DRAM2 (VERMEER_IOHC_MISC_SMN_BASE + 0x68)
#define NB_TOP_OF_DRAM3       (VERMEER_IOHC_MISC_SMN_BASE + 0x138)

void vermeer_nbio_set_top_of_memory(void)
{
	const pci_devfn_t gnb = PCI_DEV(0, 0, 0);
	const msr_t tom = rdmsr(TOP_MEM_MSR);
	const msr_t syscfg = rdmsr(SYSCFG_MSR);
	const uint32_t before = pci_s_read_config32(gnb, 0x90);

	/* The vendor preserves bits 22:0 and replaces bits 31:23 from TOP_MEM. */
	if (before == UINT32_MAX || tom.hi || !tom.lo || (tom.lo & 0x7fffff)) {
		printk(BIOS_ERR, "Vermeer NBIO TOM: invalid PCI TOM1 %08x or CPU TOM %08x:%08x\n",
		       before, tom.hi, tom.lo);
		return;
	}
	const uint32_t slot1 = (before & 0x7fffff) | (tom.lo & 0xff800000);
	pci_s_write_config32(gnb, 0x90, slot1);
	const uint32_t after = pci_s_read_config32(gnb, 0x90);
	printk(BIOS_INFO, "Vermeer NBIO TOM: PCI 00:00.0[90] %08x -> %08x expected %08x\n",
	       before, after, slot1);
	if (after != slot1) {
		printk(BIOS_ERR, "Vermeer NBIO TOM: TOM1 write did not stick\n");
		return;
	}

	uint32_t lower = smn_read32(NB_LOWER_TOP_OF_DRAM2);
	uint32_t upper = smn_read32(NB_UPPER_TOP_OF_DRAM2);
	const uint32_t old_tom3 = smn_read32(NB_TOP_OF_DRAM3);
	printk(BIOS_INFO, "Vermeer NBIO TOM: vendor SMN lower %08x upper %08x tom3 %08x\n",
	       lower, upper, old_tom3);
	if (lower == UINT32_MAX || upper == UINT32_MAX || old_tom3 == UINT32_MAX) {
		printk(BIOS_WARNING, "Vermeer NBIO TOM: TOM2/3 unavailable; no SMN writes\n");
		return;
	}

	uint64_t limit = 0, tom2 = 0, tom3 = 0;
	if (syscfg.lo & SYSCFG_MSR_TOM2En) {
		const msr_t msr = rdmsr(TOP_MEM2_MSR);
		limit = ((uint64_t)msr.hi << 32) | msr.lo;
		if ((limit & 0x0000ffffffc00000ULL) > (1ULL << 40)) {
			tom2 = 0xfd00000000ULL;
			tom3 = ((limit - 1) >> 22) | BIT(31);
		} else {
			tom2 = limit & 0x000000ffffc00000ULL;
		}
	}
	if (tom2) {
		lower = (lower & 0x7ffffe) | ((uint32_t)tom2 & 0xff800000) | 1;
		upper = (upper & ~0x1ff) | ((tom2 >> 32) & 0xff);
	}
	smn_write32(NB_LOWER_TOP_OF_DRAM2, lower);
	smn_write32(NB_UPPER_TOP_OF_DRAM2, upper);
	smn_write32(NB_TOP_OF_DRAM3, tom3);
	if (smn_read32(NB_LOWER_TOP_OF_DRAM2) != lower ||
	    smn_read32(NB_UPPER_TOP_OF_DRAM2) != upper ||
	    smn_read32(NB_TOP_OF_DRAM3) != tom3)
		printk(BIOS_ERR, "Vermeer NBIO TOM: TOM2/3 readback mismatch\n");
	else
		printk(BIOS_INFO, "Vermeer NBIO TOM: verified TOM2 %08x:%08x TOM3 %08x\n",
		       upper, lower, (uint32_t)tom3);

	/*
	 * Stock AmdNbioBaseSspPei writes IOHC 0x88/0x8c/0x90 right after TOM2/TOM3
	 * (recorded by tools/emu_stock_pei.py): 0x100, 0, 0. Left alone they keep
	 * ffc00100/ffc00000/ffc00000 here, and EDK2 pool memory got corrupted when
	 * the NVMe DMA'd a 70 MB kernel above 4 GiB (2026-11-03 21:59, 22:10).
	 */
	static const struct { uint16_t off; uint32_t val; } memmap[] = {
		{ 0x88, 0x00000100 }, { 0x8c, 0 }, { 0x90, 0 },
		/* Non-PCI MMIO windows stock enables (state capture 2026-11-02): PSP at
		   fd200000 (enable + lock) and SMU at fd000000. coreboot's PSP driver only
		   reads 0x2e0 ("No usable PSP MMIO found" until now) and the domain code
		   reserves both ranges from these registers. */
		/* PSP/SMU window enables (0x2e0 = fd200101, 0x2e8 = fd000003) disabled:
		   with them, the first PSP MMIO mailbox read hangs the core even with the
		   DF window routed (2026-11-03 22:51, 23:05). Needs the stock PSP handoff. */
	};
	for (size_t i = 0; i < ARRAY_SIZE(memmap); i++) {
		const uint32_t reg = VERMEER_IOHC_MISC_SMN_BASE + memmap[i].off;
		const uint32_t old = smn_read32(reg);
		smn_write32(reg, memmap[i].val);
		printk(BIOS_INFO, "Vermeer NBIO memmap [%08x] %08x -> %08x expected %08x\n",
		       reg, old, smn_read32(reg), memmap[i].val);
	}

	if (CONFIG(VERMEER_NBIF_STOCK)) {
		/*
		 * NBIF / IOHC / SION / IOAGR state of a real stock boot (2026-11-04). Under
		 * coreboot the I/O-die functions behind 08.1-08.3 (CPU xHCI, HD audio,
		 * SATA) never DMA: xHCI "Command Aborted", HDA response timeouts, 0 IRQs
		 * with MSI-X and INTx. Stock programs SION client weights and NBIF
		 * controls that coreboot leaves at 0.
		 */
		unsigned int bad = 0;
		for (size_t i = 0; i < ARRAY_SIZE(nbif_stock); i++) {
			smn_write32(nbif_stock[i].addr, nbif_stock[i].val);
			const uint32_t now = smn_read32(nbif_stock[i].addr);
			if (now != nbif_stock[i].val) {
				bad++;
				printk(BIOS_INFO, "Vermeer NBIF stock: %08x wrote %08x read %08x\n",
				       nbif_stock[i].addr, nbif_stock[i].val, now);
			}
		}
		printk(BIOS_INFO, "Vermeer NBIF stock: %zu registers, %u did not keep the value\n",
		       ARRAY_SIZE(nbif_stock), bad);
	}

	if (CONFIG(VERMEER_NBIO_IOAPIC)) {
		/*
		 * NBIO (IOMMU) IO-APIC, as stock AmdNbioBaseSspPei: IOHC 0x2f4 = 0,
		 * 0x2f0 = fec01000, then | 1 (enable). The DSDT _PRT routes PCIe INTx to
		 * GSI 24.. on it; without it Linux in ACPI mode cannot route them and the
		 * NVMe probe fails (2026-11-04 22:24). The domain reports it via 0x2f0
		 * (IOMMU_IOAPIC_IDX) and the MADT adds it after the FCH IO-APIC (GSI 24).
		 */
		const uint32_t ioa = VERMEER_IOHC_MISC_SMN_BASE + 0x2f0;
		smn_write32(ioa + 4, 0);
		smn_write32(ioa, GNB_IO_APIC_ADDR);
		smn_write32(ioa, GNB_IO_APIC_ADDR | 1);
		/* IO-APIC ID 1 (the FCH IO-APIC is 0): index 0, ID in bits 27:24 */
		write32p(GNB_IO_APIC_ADDR, 0);
		write32p(GNB_IO_APIC_ADDR + 0x10, GNB_IOAPIC_ID << 24);
		write32p(GNB_IO_APIC_ADDR, 1);
		printk(BIOS_INFO, "Vermeer NBIO IO-APIC: IOHC 2f0 %08x, version reg %08x\n",
		       smn_read32(ioa), read32p(GNB_IO_APIC_ADDR + 0x10));
	}

	if (CONFIG(VERMEER_PSP_SMU_BARS)) {
		/*
		 * Stock order (emulated with these registers starting at 0, 2026-11-04):
		 * AmdNbioBaseSspPei: IOHC 0x2e8 = fd000000, |1 (enable), |2 (lock);
		 * AmdPspPeiV2Ssp: IOHC 0x2e0 = fd200101, MSR C00110A2 = fd200000. The
		 * 11-03 attempt set only the two BARs, without the MSR, and the first PSP
		 * mailbox access hung. With the MSR coreboot's PSP driver finds the PSP and
		 * can send BootDone, which stock sends at ReadyToBoot.
		 */
		const uint32_t smu = VERMEER_IOHC_MISC_SMN_BASE + 0x2e8;
		const uint32_t psp = VERMEER_IOHC_MISC_SMN_BASE + 0x2e0;
		printk(BIOS_INFO, "Vermeer PSP/SMU BARs before: 2e0 %08x 2e8 %08x C00110A2 %08x\n",
		       smn_read32(psp), smn_read32(smu), rdmsr(0xc00110a2).lo);
		smn_write32(smu + 4, 0);
		smn_write32(smu, 0xfd000000);
		smn_write32(smu, 0xfd000001);
		smn_write32(smu, 0xfd000003);
		smn_write32(psp + 4, 0);
		smn_write32(psp, 0xfd200101);
		const msr_t pa = { .lo = 0xfd200000, .hi = 0 };
		wrmsr(0xc00110a2, pa);
		printk(BIOS_INFO, "Vermeer PSP/SMU BARs after: 2e0 %08x 2e8 %08x C00110A2 %08x\n",
		       smn_read32(psp), smn_read32(smu), rdmsr(0xc00110a2).lo);
	}
}

/* PCIe capability registers coreboot's pci_def.h does not name. */
#define PCI_EXP_LNKCAP2_OFF	0x2c
#define PCI_EXP_LNKCTL2_OFF	0x30
#define PCI_EXP_LNKSTA2_OFF	0x32

static bool link_ready(uint16_t status, uint32_t linkcap)
{
	return status != 0xffff && linkcap != 0xffffffff && ((status >> 4) & 0x3f) &&
		!(status & PCI_EXP_LNKSTA_LT) &&
		(!(linkcap & BIT(20)) || (status & PCI_EXP_LNKSTA_DLLLA));
}

static void log_link(struct device *dev, unsigned int cap, const char *when)
{
	printk(BIOS_INFO, "Vermeer: %s %s cap %08x cap2 %08x ctl %04x ctl2 %04x sta %04x sta2 %04x\n",
	       dev_path(dev), when,
	       pci_read_config32(dev, cap + PCI_EXP_LNKCAP),
	       pci_read_config32(dev, cap + PCI_EXP_LNKCAP2_OFF),
	       pci_read_config16(dev, cap + PCI_EXP_LNKCTL),
	       pci_read_config16(dev, cap + PCI_EXP_LNKCTL2_OFF),
	       pci_read_config16(dev, cap + PCI_EXP_LNKSTA),
	       pci_read_config16(dev, cap + PCI_EXP_LNKSTA2_OFF));
}

/*
 * DXIO trains links asynchronously: the firmware event sequence ends before the
 * LTSSM reaches L0, so reading Link Status immediately afterwards reports an
 * in-progress training. Poll first and only write Link Control once the link
 * has had time to settle, because a retrain restarts the LTSSM from Detect and
 * discards whatever the firmware had already negotiated.
 */
static uint16_t settle_link(struct device *dev, unsigned int cap, uint32_t linkcap)
{
	uint16_t status = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
	struct stopwatch sw;
	stopwatch_init_msecs_expire(&sw, 3000);
	while (!stopwatch_expired(&sw)) {
		mdelay(10);
		const uint16_t now = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
		if (now != status) {
			printk(BIOS_INFO, "Vermeer: %s link %04x -> %04x sta2 %04x\n",
			       dev_path(dev), status, now,
			       pci_read_config16(dev, cap + PCI_EXP_LNKSTA2_OFF));
			status = now;
		}
		if (link_ready(now, linkcap))
			break;
	}
	return status;
}

static void dxio_query_status(void)
{
	/*
	 * 1.J5 SmuV11PeiVMR at 09e65119 passes message 8 with DXIO request in arg0.
	 * Its PCIe module queries 0x13 before loading the topology; request 9 polls
	 * state. Neither request supplies a topology or starts lane reconfiguration.
	 */
	const uint32_t response = smn_read32(SMN_SMU_MESG_RESP);
	if (!response || response == 0xffffffff) {
		printk(BIOS_WARNING, "Vermeer: DXIO query skipped, SMU response %08x\n", response);
		return;
	}
	static const uint32_t queries[] = { 0x13, 9 };
	for (size_t i = 0; i < ARRAY_SIZE(queries); i++) {
		struct smu_payload payload = { .msg = { queries[i] } };
		const int32_t result = send_smu_message_raw(SMC_MSG_DXIO_SERVICE, &payload);
		printk(BIOS_INFO, "Vermeer: DXIO query %02x SMU response %08x "
		       "args %08x %08x %08x %08x %08x %08x\n", queries[i], result,
		       payload.msg[0], payload.msg[1], payload.msg[2], payload.msg[3],
		       payload.msg[4], payload.msg[5]);
		if (result != SMU_MESG_RESP_OK)
			break;
	}
}

/* Read-only LC history. The selected stock PCIe module uses this PORT_SPACE
 * formula at 09e48fe2 for adjacent LC_SPEED_CNTL (offset290); the stock
 * Promontory module polls LC_STATE0 at294, and AMD's openSIL reads294..2a8.
 * Keep raw bytes: a newer architecture's state names are not a Vermeer decoder.
 */
/* LC register bank of a root port. Same PORT_SPACE arithmetic as the stock
 * PCIe module at 09e48fe2: 11140290 + (RBIndex + wrapper*4)*100000 + port*1000.
 */
static uint32_t port_smn_base(struct device *dev)
{
	unsigned int wrapper, port;
	switch (dev->path.pci.devfn) {
	case PCI_DEVFN(1, 1):
		wrapper = 0;
		port = 1;
		break;
	case PCI_DEVFN(1, 3):
		wrapper = 0;
		port = 0;
		break;
	case PCI_DEVFN(3, 1):
		wrapper = 1;
		port = 0;
		break;
	/* Split slot modes only. Port numbers follow the function number; not confirmed. */
	case PCI_DEVFN(3, 2):
		wrapper = 1;
		port = 1;
		break;
	case PCI_DEVFN(3, 3):
		wrapper = 1;
		port = 2;
		break;
	case PCI_DEVFN(3, 4):
		wrapper = 1;
		port = 3;
		break;
	default: return 0;
	}
	return 0x11140000U + VERMEER_NBIO_SMN_OFFSET + (wrapper << 22) + (port << 12);
}

static void log_training_history(struct device *dev, const char *when)
{
	const uint32_t base = port_smn_base(dev);
	if (!base)
		return;
	uint32_t history[6];
	/* Take the entire snapshot before printing, to limit UART timing effects. */
	const uint32_t control = smn_read32(base + 0x80);
	const uint32_t speed = smn_read32(base + 0x290);
	for (unsigned int i = 0; i < ARRAY_SIZE(history); i++)
		history[i] = smn_read32(base + 0x294 + i * 4);
	printk(BIOS_INFO, "Vermeer LTSSM: %s %s base %08x control %08x speed %08x\n",
	       dev_path(dev), when, base, control, speed);
	printk(BIOS_INFO, "Vermeer LC_STATE0-5: %08x %08x %08x %08x %08x %08x current-raw %02x\n",
	       history[0], history[1], history[2], history[3], history[4], history[5],
	       history[0] & 0xff);
	if (control == UINT32_MAX || speed == UINT32_MAX || history[0] == UINT32_MAX)
		printk(BIOS_WARNING, "Vermeer LTSSM: unavailable register(s); do not decode this snapshot\n");
}

static uint16_t retrain_link(struct device *dev, unsigned int cap, unsigned int speed,
			     uint32_t linkcap)
{
	/* Target Link Speed is defined in Link Control 2 for PCIe capability v2+. */
	if ((pci_read_config16(dev, cap + PCI_EXP_FLAGS) & PCI_EXP_FLAGS_VERS) >= 2) {
		uint16_t ctrl2 = pci_read_config16(dev, cap + PCI_EXP_LNKCTL2_OFF);
		ctrl2 = (ctrl2 & ~0xf) | speed;
		pci_write_config16(dev, cap + PCI_EXP_LNKCTL2_OFF, ctrl2);
	}
	uint16_t ctrl = pci_read_config16(dev, cap + PCI_EXP_LNKCTL);
	ctrl &= ~(PCI_EXP_LNKCTL_LD | PCI_EXP_LNKCTL_RL);
	pci_write_config16(dev, cap + PCI_EXP_LNKCTL, ctrl);
	mdelay(1);
	pci_write_config16(dev, cap + PCI_EXP_LNKCTL, ctrl | PCI_EXP_LNKCTL_RL);
	struct stopwatch sw;
	uint16_t status;
	stopwatch_init_msecs_expire(&sw, 500);
	do {
		mdelay(1);
		status = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
		if (link_ready(status, linkcap))
			break;
	} while (!stopwatch_expired(&sw));
	printk(BIOS_INFO, "Vermeer: %s retrain Gen%u: link %04x ctl %04x\n",
	       dev_path(dev), speed, status, pci_read_config16(dev, cap + PCI_EXP_LNKCTL));
	return status;
}

/* PCIE_LC_SPEED_CNTL, offset 0x290 of the port bank. Bit names from AMD's
 * pcie_6_1_0_sh_mask.h; the stock PCIe module (09e48be1/09e4900a) reads the
 * same register and clamps the requested speed with masks 1/3/7/0xf built
 * from bits 0/1/2, which is why the failed ports' Gen3 request collapse to a
 * Gen1-only Link Capability.
 */
#define LC_SPEED_CNTL			0x290
#define LC_SPEED_GEN2_STRAP		BIT(0)
#define LC_SPEED_GEN3_STRAP		BIT(1)
#define LC_SPEED_GEN4_STRAP		BIT(2)
#define LC_SPEED_STRAPS			(LC_SPEED_GEN2_STRAP | LC_SPEED_GEN3_STRAP | \
					 LC_SPEED_GEN4_STRAP)
#define LC_SPEED_CURRENT_RATE		(0x7 << 5)
#define LC_SPEED_RATE_ADVERTISED	(0x7 << 8)
#define LC_SPEED_OVERRIDE_EN		BIT(11)
#define LC_SPEED_OVERRIDE		(0x7 << 12)

static unsigned int link_speed(uint16_t status)
{
	return status & 0xf;
}

static void print_speed_state(struct device *dev, unsigned int cap, const char *when)
{
	const uint32_t base = port_smn_base(dev);
	const uint32_t speed = base ? smn_read32(base + LC_SPEED_CNTL) : UINT32_MAX;
	printk(BIOS_INFO, "Vermeer speed: %s %s cap %08x cap2 %08x ctl2 %04x "
	       "speed-reg %08x rate %u advertised %u\n",
	       dev_path(dev), when,
	       pci_read_config32(dev, cap + PCI_EXP_LNKCAP),
	       pci_read_config32(dev, cap + PCI_EXP_LNKCAP2_OFF),
	       pci_read_config16(dev, cap + PCI_EXP_LNKCTL2_OFF), speed,
	       (speed >> 5) & 0x7, (speed >> 8) & 0x7);
}

/*
 * Runtime speed-change experiment. Bounded and self-restoring: the port ends at
 * Gen1 (the speed the firmware asked DXIO for) unless a faster rate was
 * actually negotiated, so a failed step cannot leave a dead link behind.
 */
static uint16_t pcie_speed_experiment(struct device *dev, unsigned int cap,
				      uint32_t linkcap)
{
	const uint32_t base = port_smn_base(dev);
	if (!base)
		return pci_read_config16(dev, cap + PCI_EXP_LNKSTA);

	const uint32_t speed_orig = smn_read32(base + LC_SPEED_CNTL);
	const uint32_t cap_orig = pci_read_config32(dev, cap + PCI_EXP_LNKCAP);
	const uint32_t cap2_orig = pci_read_config32(dev, cap + PCI_EXP_LNKCAP2_OFF);

	print_speed_state(dev, cap, "start");
	if (cap_orig == UINT32_MAX || speed_orig == UINT32_MAX) {
		printk(BIOS_WARNING, "Vermeer speed: %s unreadable, skipping\n",
		       dev_path(dev));
		return pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
	}

	/* Probe 1: is the advertised capability writable at all? */
	pci_write_config32(dev, cap + PCI_EXP_LNKCAP, (cap_orig & ~0xfU) | 3);
	pci_write_config32(dev, cap + PCI_EXP_LNKCAP2_OFF, (cap2_orig & ~0x1eU) | 0x0e);
	const uint32_t cap_rb = pci_read_config32(dev, cap + PCI_EXP_LNKCAP);
	const uint32_t cap2_rb = pci_read_config32(dev, cap + PCI_EXP_LNKCAP2_OFF);
	printk(BIOS_INFO, "Vermeer speed: %s capability write -> cap %08x cap2 %08x "
	       "(%s)\n", dev_path(dev), cap_rb, cap2_rb,
	       (cap_rb & 0xf) >= 2 ? "writable" : "read-only");

	/* Probe 2: do the Gen2/Gen3/Gen4 enable straps stick? */
	smn_write32(base + LC_SPEED_CNTL, speed_orig | LC_SPEED_STRAPS);
	const uint32_t speed_rb = smn_read32(base + LC_SPEED_CNTL);
	printk(BIOS_INFO, "Vermeer speed: %s strap write %08x -> %08x (%s)\n",
	       dev_path(dev), speed_orig, speed_rb,
	       (speed_rb & LC_SPEED_STRAPS) == LC_SPEED_STRAPS ?
	       "writable" : "read-only");

	uint16_t status = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
	for (unsigned int target = 2; target <= 3; target++) {
		linkcap = pci_read_config32(dev, cap + PCI_EXP_LNKCAP);
		if (link_speed(linkcap) < target)
			printk(BIOS_WARNING, "Vermeer speed: %s advertises Gen%u, "
			       "attempting Gen%u anyway\n", dev_path(dev),
			       link_speed(linkcap), target);
		/* Ask for the rate in both places the hardware can read it. */
		smn_write32(base + LC_SPEED_CNTL,
			    smn_read32(base + LC_SPEED_CNTL) | LC_SPEED_OVERRIDE_EN |
			    (target << 12));
		status = retrain_link(dev, cap, target, linkcap);
		status = settle_link(dev, cap, linkcap);
		log_link(dev, cap, "after speed change");
		log_training_history(dev, "after speed change");
		print_speed_state(dev, cap, "after speed change");
		printk(BIOS_INFO, "Vermeer speed: %s target Gen%u -> sta %04x "
		       "(Gen%u x%u)\n", dev_path(dev), target, status,
		       link_speed(status), (status >> 4) & 0x3f);
		if (!link_ready(status, linkcap) || link_speed(status) < target)
			break;
		printk(BIOS_INFO, "Vermeer speed: %s Gen%u negotiated\n",
		       dev_path(dev), target);
	}

	linkcap = pci_read_config32(dev, cap + PCI_EXP_LNKCAP);
	status = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
	if (!link_ready(status, linkcap) || link_speed(status) < 1) {
		printk(BIOS_WARNING, "Vermeer speed: %s falling back to Gen1\n",
		       dev_path(dev));
		/* Drop the straps first: while they are set the LTSSM keeps
		 * attempting the faster rate and never reaches L0 again.
		 */
		smn_write32(base + LC_SPEED_CNTL, speed_orig);
		status = retrain_link(dev, cap, 1, linkcap);
		status = settle_link(dev, cap, linkcap);
		log_link(dev, cap, "after Gen1 fallback");
		log_training_history(dev, "after Gen1 fallback");
	}

	const unsigned int final = link_speed(status);
	if (final > 1 && link_ready(status, linkcap)) {
		/* Keep the straps, advertise what the port achieves, and hand LNKCTL2
		 * back the target control instead of a stale override.
		 */
		const unsigned int sls = MIN(final, 3);
		smn_write32(base + LC_SPEED_CNTL,
			    (speed_orig | LC_SPEED_STRAPS | (sls << 12)) &
			    ~LC_SPEED_OVERRIDE_EN);
		pci_write_config32(dev, cap + PCI_EXP_LNKCAP, (cap_orig & ~0xfU) | sls);
		pci_write_config32(dev, cap + PCI_EXP_LNKCAP2_OFF,
				   (cap2_orig & ~0x1eU) | ((1 << (sls + 1)) - 2));
		printk(BIOS_INFO, "Vermeer speed: %s kept Gen%u, cap %08x cap2 %08x speed-reg %08x\n",
		       dev_path(dev), final,
		       pci_read_config32(dev, cap + PCI_EXP_LNKCAP),
		       pci_read_config32(dev, cap + PCI_EXP_LNKCAP2_OFF),
		       smn_read32(base + LC_SPEED_CNTL));
	} else {
		smn_write32(base + LC_SPEED_CNTL, speed_orig);
		pci_write_config32(dev, cap + PCI_EXP_LNKCAP, cap_orig);
		pci_write_config32(dev, cap + PCI_EXP_LNKCAP2_OFF, cap2_orig);
		if (pci_read_config16(dev, cap + PCI_EXP_LNKCTL2_OFF) & 0xf)
			pci_write_config16(dev, cap + PCI_EXP_LNKCTL2_OFF,
					   (pci_read_config16(dev, cap + PCI_EXP_LNKCTL2_OFF) & ~0xf) | 1);
		/* Last resort: the port must end in a trained link. */
		linkcap = pci_read_config32(dev, cap + PCI_EXP_LNKCAP);
		status = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
		if (!link_ready(status, linkcap)) {
			status = retrain_link(dev, cap, 1, linkcap);
			status = settle_link(dev, cap, linkcap);
			log_link(dev, cap, "after restore retrain");
		}
		print_speed_state(dev, cap, "restored");
	}
	return status;
}

/* Stock Promontory init restores its configured speed through PcieSetSpeed
 * after chipset setup. This opt-in probe tests the SMU path rather than
 * repeating the unsuccessful direct LC_SPEED_CNTL writes on GPU/NVMe.
 */
static uint16_t wait_smu_speed(struct device *dev, unsigned int cap, uint32_t linkcap,
			       unsigned int speed, unsigned int width)
{
	struct stopwatch sw;
	uint16_t status;
	stopwatch_init_msecs_expire(&sw, 3000);
	do {
		status = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
		if (link_ready(status, linkcap) && (status & 0xf) == speed &&
		    ((status >> 4) & 0x3f) == width)
			break;
		mdelay(10);
	} while (!stopwatch_expired(&sw));
	return status;
}

static uint16_t chipset_smu_speed_experiment(struct device *dev, unsigned int cap,
					   uint32_t linkcap)
{
	const unsigned int target = CONFIG_VERMEER_PCIE_SMU_TARGET_SPEED;
	const uint16_t before = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
	const unsigned int width = (before >> 4) & 0x3f;
	if (target < 2 || target > 3 || (linkcap & 0xf) < target ||
	    !link_ready(before, linkcap))
		return before;
	printk(BIOS_INFO, "Vermeer SMU speed: %s Gen%u x%u -> Gen%u\n",
	       dev_path(dev), before & 0xf, width, target);
	const bool accepted = vermeer_dxio_set_chipset_speed(target);
	uint16_t status = wait_smu_speed(dev, cap, linkcap, target, width);
	log_link(dev, cap, "after SMU speed request");
	log_training_history(dev, "after SMU speed request");
	if (accepted && link_ready(status, linkcap) && (status & 0xf) == target &&
	    ((status >> 4) & 0x3f) == width) {
		printk(BIOS_INFO, "Vermeer SMU speed: negotiated Gen%u x%u\n", target, width);
		return status;
	}
	printk(BIOS_WARNING, "Vermeer SMU speed: accepted %u link %04x; requesting Gen1\n",
	       accepted, status);
	const bool restored = vermeer_dxio_set_chipset_speed(1);
	status = wait_smu_speed(dev, cap, linkcap, 1, width);
	if (!link_ready(status, linkcap) || (status & 0xf) != 1)
		status = retrain_link(dev, cap, 1, linkcap);
	log_link(dev, cap, "after SMU Gen1 fallback");
	log_training_history(dev, "after SMU Gen1 fallback");
	printk(BIOS_INFO, "Vermeer SMU speed: fallback accepted %u link %04x%s\n",
	       restored, status,
	       link_ready(status, linkcap) && (status & 0xf) == 1 &&
	       ((status >> 4) & 0x3f) == width ? " restored" : " NOT restored");
	return status;
}

/*
 * Optional deep, read-only dump for link diagnosis.
 * Everything here only reads: config space, the port's SMN bank, extended
 * capabilities and sampled LC state. Nothing is written, so it cannot change
 * link behaviour; the cost is UART time and log size.
 */
#if CONFIG(VERMEER_PCIE_DEBUG_DUMP)

static void dbg_cfg_space(struct device *dev, const char *tag)
{
	printk(BIOS_INFO, "Vermeer dbg %s %s: config space 00-ff\n", dev_path(dev), tag);
	for (unsigned int off = 0; off < 0x100; off += 16) {
		printk(BIOS_INFO, "Vermeer dbg  %03x: %08x %08x %08x %08x\n", off,
		       pci_read_config32(dev, off), pci_read_config32(dev, off + 4),
		       pci_read_config32(dev, off + 8), pci_read_config32(dev, off + 12));
	}
}

static void dbg_ext_caps(struct device *dev, const char *tag)
{
	unsigned int pos = pci_read_config16(dev, 0x100) ? 0x100 : 0;
	printk(BIOS_INFO, "Vermeer dbg %s %s: extended capabilities\n", dev_path(dev), tag);
	for (unsigned int i = 0; pos && pos < 0x1000 && i < 12; i++) {
		const uint32_t header = pci_read_config32(dev, pos);
		const unsigned int id = header & 0xffff;
		const unsigned int version = (header >> 16) & 0xf;
		const unsigned int next = (header >> 20) & 0xffc;
		printk(BIOS_INFO, "Vermeer dbg  ext %03x id %04x ver %u next %03x\n",
		       pos, id, version, next);
		if (id == 0x0001) { /* Advanced Error Reporting */
			printk(BIOS_INFO, "Vermeer dbg  AER uncorr %08x corr %08x "
			       "hdrlog %08x\n",
			       pci_read_config32(dev, pos + 0x04),
			       pci_read_config32(dev, pos + 0x08),
			       pci_read_config32(dev, pos + 0x0c));
			printk(BIOS_INFO, "Vermeer dbg  AER src %08x tlp %08x %08x %08x %08x\n",
			       pci_read_config32(dev, pos + 0x10),
			       pci_read_config32(dev, pos + 0x14),
			       pci_read_config32(dev, pos + 0x18),
			       pci_read_config32(dev, pos + 0x1c),
			       pci_read_config32(dev, pos + 0x20));
		}
		if (next == pos)
			break;
		pos = next;
	}
}

static void dbg_link_decode(struct device *dev, unsigned int cap, const char *tag)
{
	const uint32_t linkcap = pci_read_config32(dev, cap + PCI_EXP_LNKCAP);
	const uint16_t linkctl = pci_read_config16(dev, cap + PCI_EXP_LNKCTL);
	const uint16_t linksta = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
	const uint32_t linkcap2 = pci_read_config32(dev, cap + PCI_EXP_LNKCAP2_OFF);
	const uint16_t linkctl2 = pci_read_config16(dev, cap + PCI_EXP_LNKCTL2_OFF);
	const uint16_t linksta2 = pci_read_config16(dev, cap + PCI_EXP_LNKSTA2_OFF);
	const uint16_t devsta = pci_read_config16(dev, cap + PCI_EXP_DEVSTA);
	const uint16_t slotsta = pci_read_config16(dev, cap + PCI_EXP_SLTSTA);
	printk(BIOS_INFO, "Vermeer dbg %s %s: LNKCAP %08x max-Gen%u max-x%u aspm %u "
	       "l0s %u l1 %u dllla-cap %u\n", dev_path(dev), tag, linkcap,
	       linkcap & 0xf, (linkcap >> 4) & 0x3f, (linkcap >> 10) & 3,
	       (linkcap >> 11) & 1, (linkcap >> 12) & 1, (linkcap >> 20) & 1);
	printk(BIOS_INFO, "Vermeer dbg %s %s: LNKCTL %04x aspm %u ld %u rl %u ccc %u "
	       "drs %u aes %u cde %u\n", dev_path(dev), tag, linkctl,
	       linkctl & 3, (linkctl >> 4) & 1, (linkctl >> 5) & 1,
	       (linkctl >> 6) & 1, (linkctl >> 7) & 1, (linkctl >> 8) & 1,
	       (linkctl >> 9) & 1);
	printk(BIOS_INFO, "Vermeer dbg %s %s: LNKSTA %04x Gen%u x%u lt %u dllla %u "
	       "speed-changed %u\n", dev_path(dev), tag, linksta, linksta & 0xf,
	       (linksta >> 4) & 0x3f, (linksta >> 11) & 1, (linksta >> 13) & 1,
	       (linksta >> 14) & 1);
	printk(BIOS_INFO, "Vermeer dbg %s %s: LNKCTL2 %04x target-Gen%u width-sel %u "
	       "compliance %u\n", dev_path(dev), tag, linkctl2, linkctl2 & 0xf,
	       (linkctl2 >> 5) & 1, (linkctl2 >> 10) & 1);
	printk(BIOS_INFO, "Vermeer dbg %s %s: LNKCAP2 %08x LNKSTA2 %04x DEVSTA %04x "
	       "(ced %u nfed %u fed %u urd %u auxp %u trpnd %u) SLTSTA %04x\n",
	       dev_path(dev), tag, linkcap2, linksta2, devsta,
	       devsta & 1, (devsta >> 1) & 1, (devsta >> 2) & 1, (devsta >> 3) & 1,
	       (devsta >> 4) & 1, (devsta >> 5) & 1, slotsta);
}

static void dbg_port_bank(struct device *dev, const char *tag)
{
	const uint32_t base = port_smn_base(dev);
	if (!base)
		return;
	printk(BIOS_INFO, "Vermeer dbg %s %s: SMN bank %08x window 200-2fc\n",
	       dev_path(dev), tag, base);
	for (uint32_t off = 0x200; off < 0x300; off += 16) {
		printk(BIOS_INFO, "Vermeer dbg  +%03x: %08x %08x %08x %08x\n", off,
		       smn_read32(base + off), smn_read32(base + off + 4),
		       smn_read32(base + off + 8), smn_read32(base + off + 12));
	}
	printk(BIOS_INFO, "Vermeer dbg %s %s: SMN bank window 080-09c\n",
	       dev_path(dev), tag);
	for (uint32_t off = 0x80; off < 0xa0; off += 16) {
		printk(BIOS_INFO, "Vermeer dbg  +%03x: %08x %08x %08x %08x\n", off,
		       smn_read32(base + off), smn_read32(base + off + 4),
		       smn_read32(base + off + 8), smn_read32(base + off + 12));
	}
}

static void dbg_lc_samples(struct device *dev, const char *tag)
{
	const uint32_t base = port_smn_base(dev);
	if (!base)
		return;
	uint32_t samples[8];
	for (size_t i = 0; i < ARRAY_SIZE(samples); i++) {
		samples[i] = smn_read32(base + 0x294);
		mdelay(2);
	}
	printk(BIOS_INFO, "Vermeer dbg %s %s: LC_STATE0 samples", dev_path(dev), tag);
	for (size_t i = 0; i < ARRAY_SIZE(samples); i++)
		printk(BIOS_INFO, " %08x", samples[i]);
	printk(BIOS_INFO, "\n");
}

/* After enumeration: what did the NVMe endpoint itself negotiate? */
static void dbg_nvme_endpoint(const char *when)
{
	for (struct device *dev = all_devices; dev; dev = dev->next) {
		if (!dev->enabled || dev->path.type != DEVICE_PATH_PCI ||
		    dev->class != 0x010802)
			continue;
		const unsigned int cap = pci_find_capability(dev, PCI_CAP_ID_PCIE);
		printk(BIOS_INFO, "Vermeer dbg NVMe %s: %s\n", when, dev_path(dev));
		if (cap)
			dbg_link_decode(dev, cap, when);
		else
			printk(BIOS_INFO, "Vermeer dbg NVMe: no PCIe capability\n");
		struct device *bridge = dev->upstream ? dev->upstream->dev : NULL;
		if (bridge && bridge->path.type == DEVICE_PATH_PCI) {
			const unsigned int bcap = pci_find_capability(bridge, PCI_CAP_ID_PCIE);
			printk(BIOS_INFO, "Vermeer dbg NVMe upstream %s\n", dev_path(bridge));
			if (bcap)
				dbg_link_decode(bridge, bcap, when);
			dbg_cfg_space(bridge, when);
			dbg_port_bank(bridge, when);
			dbg_ext_caps(bridge, when);
		}
	}
}

#else

static inline void dbg_cfg_space(struct device *dev, const char *tag) { }
static inline void dbg_ext_caps(struct device *dev, const char *tag) { }
static inline void dbg_link_decode(struct device *dev, unsigned int cap, const char *tag) { }
static inline void dbg_port_bank(struct device *dev, const char *tag) { }
static inline void dbg_lc_samples(struct device *dev, const char *tag) { }
static inline void dbg_nvme_endpoint(const char *when) { }

#endif

/*
 * Stock's builder stores Gen3 in the descriptor for the "ESM sequence later"
 * path: early training starts lower and the speed is raised afterwards through
 * PcieSetSpeed (DXIO request 0x810). Try the same on the GPU/NVMe engines after
 * a proven Gen2 link, keeping the pre-request speed as the fallback.
 */
static uint16_t endpoint_smu_speed_experiment(struct device *dev, unsigned int cap,
					      uint32_t linkcap, unsigned int index)
{
	const unsigned int target = index == 0 ? CONFIG_VERMEER_PCIE_SMU_GPU_TARGET_SPEED :
				    CONFIG_VERMEER_PCIE_SMU_ENDPOINT_TARGET_SPEED;
	const uint16_t before = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
	const unsigned int width = (before >> 4) & 0x3f;
	const unsigned int current = before & 0xf;
	/*
	 * LNKCAP is not checked against the target: the descriptor speed field
	 * also sets LNKCAP, and descriptor Gen3 breaks training (2026-11-02
	 * 16:32 boot), so a Gen2-trained port always reports Gen2 here. The SMU
	 * request is what is expected to raise the strap.
	 */
	if (target < 2 || target > 4 || !link_ready(before, linkcap) ||
	    target <= current)
		return before;
	printk(BIOS_INFO, "Vermeer endpoint SMU speed: %s engine %u Gen%u x%u -> Gen%u\n",
	       dev_path(dev), index, current, width, target);
	const bool accepted = vermeer_dxio_set_engine_speed(index, target);
	uint16_t status = wait_smu_speed(dev, cap, linkcap, target, width);
	log_link(dev, cap, "after endpoint SMU speed request");
	log_training_history(dev, "after endpoint SMU speed request");
	if (accepted && link_ready(status, linkcap) && (status & 0xf) == target &&
	    ((status >> 4) & 0x3f) == width) {
		printk(BIOS_INFO, "Vermeer endpoint SMU speed: negotiated Gen%u x%u\n",
		       target, width);
		return status;
	}
	printk(BIOS_WARNING,
	       "Vermeer endpoint SMU speed: accepted %u link %04x; restoring Gen%u\n",
	       accepted, status, current);
	bool restored = vermeer_dxio_set_engine_speed(index, current);
	status = wait_smu_speed(dev, cap, linkcap, current, width);
	if (!link_ready(status, linkcap) || (status & 0xf) != current)
		status = retrain_link(dev, cap, current, linkcap);
	if (current > 1 && (!link_ready(status, linkcap) || (status & 0xf) != current)) {
		restored = vermeer_dxio_set_engine_speed(index, 1) && restored;
		status = wait_smu_speed(dev, cap, linkcap, 1, width);
		if (!link_ready(status, linkcap) || (status & 0xf) != 1)
			status = retrain_link(dev, cap, 1, linkcap);
	}
	log_link(dev, cap, "after endpoint SMU fallback");
	log_training_history(dev, "after endpoint SMU fallback");
	printk(BIOS_INFO, "Vermeer endpoint SMU speed: fallback accepted %u link %04x%s\n",
	       restored, status,
	       link_ready(status, linkcap) ? " restored" : " NOT restored");
	return status;
}

/* Only scan the populated stock ports if hardware reports a trained link. */
void vermeer_check_external_links(void)
{
	if (CONFIG(VERMEER_NATIVE_DXIO))
		vermeer_dxio_init();
	dxio_query_status();	static const unsigned int ports[] = {
		PCI_DEVFN(1, 1), /* NVMe */
		PCI_DEVFN(1, 3), /* Promontory */
		PCI_DEVFN(3, 1), /* graphics */
		PCI_DEVFN(3, 2), /* the rest only exist when the slot is split */
		PCI_DEVFN(3, 3),
		PCI_DEVFN(3, 4),
	};
	static const uint8_t extra_ports[] = { 0, 1, 2, 3 };
	const unsigned int slot_mode = vermeer_pcie_slot_mode();
	const size_t port_count = 3 + extra_ports[slot_mode > 3 ? 0 : slot_mode];
	for (size_t i = 0; i < port_count; i++) {
		struct device *dev = pcidev_on_root(PCI_SLOT(ports[i]), PCI_FUNC(ports[i]));
		if (!dev || pci_read_config16(dev, PCI_VENDOR_ID) != 0x1022)
			continue;
		const unsigned int cap = pci_find_capability(dev, PCI_CAP_ID_PCIE);
		if (!cap)
			continue;
		uint16_t status = pci_read_config16(dev, cap + PCI_EXP_LNKSTA);
		const uint32_t linkcap = pci_read_config32(dev, cap + PCI_EXP_LNKCAP);
		log_link(dev, cap, "after DXIO");
		log_training_history(dev, "before settle/retrain");
		dbg_link_decode(dev, cap, "after DXIO");
		dbg_ext_caps(dev, "after DXIO");
		dbg_cfg_space(dev, "after DXIO");
		dbg_port_bank(dev, "after DXIO");
		dbg_lc_samples(dev, "after DXIO");
		if (status != 0xffff && linkcap != 0xffffffff && !link_ready(status, linkcap)) {
			status = settle_link(dev, cap, linkcap);
			log_training_history(dev, "after passive settle");
		}
		if (!link_ready(status, linkcap) && status != 0xffff && linkcap != 0xffffffff) {
			/* B450 is validated to Gen3 only; a failed Gen4 GPU link retries at Gen3, then Gen1. */
			const unsigned int speed = MIN(linkcap & 0xf, 3);
			if (speed) {
				status = retrain_link(dev, cap, speed, linkcap);
				log_link(dev, cap, "after retrain");
				log_training_history(dev, "after retrain");
			}
			if (speed > 1 && !link_ready(status, linkcap)) {
				status = retrain_link(dev, cap, 1, linkcap);
				log_link(dev, cap, "after Gen1 retrain");
				log_training_history(dev, "after Gen1 retrain");
			}
		}
		if (CONFIG(VERMEER_PCIE_SMU_SPEED_EXPERIMENT) &&
		    dev->path.pci.devfn == PCI_DEVFN(1, 3) && link_ready(status, linkcap))
			status = chipset_smu_speed_experiment(dev, cap, linkcap);
		/* Post-training speed rise on the endpoints (stock ESM path). */
		if (CONFIG(VERMEER_PCIE_SMU_ENDPOINT_SPEED) && link_ready(status, linkcap) &&
		    (dev->path.pci.devfn == PCI_DEVFN(3, 1) ||
		     dev->path.pci.devfn == PCI_DEVFN(1, 1)))
			status = endpoint_smu_speed_experiment(dev, cap, linkcap,
					dev->path.pci.devfn == PCI_DEVFN(3, 1) ? 0 : 1);
		/* Separate direct-register experiment for GPU/NVMe. */
		if (CONFIG(VERMEER_PCIE_SPEED_EXPERIMENT) && link_ready(status, linkcap) &&
		    (dev->path.pci.devfn == PCI_DEVFN(3, 1) ||
		     dev->path.pci.devfn == PCI_DEVFN(1, 1)))
			status = pcie_speed_experiment(dev, cap, linkcap);
		const unsigned int width = (status >> 4) & 0x3f;
		/* LNKCAP bit 20 says whether DLL Active reporting is supported. */
		const bool active = link_ready(status, linkcap);
		dev->enabled = active;
		printk(BIOS_INFO, "Vermeer: %s link %04x width %u, scan %s\n",
		       dev_path(dev), status, width, active ? "enabled" : "disabled");
	}
}

static void vermeer_check_io_decode(void *unused)
{
	/* dev->class includes programming interface; match xHCI, AHCI and NVMe exactly. */
	for (struct device *dev = all_devices; dev; dev = dev->next) {
		if (!dev->enabled || dev->path.type != DEVICE_PATH_PCI)
			continue;
		if (dev->class != 0x0c0330 && dev->class != 0x010601 && dev->class != 0x010802)
			continue;
		const unsigned int pm = pci_find_capability(dev, PCI_CAP_ID_PM);
		if (pm) {
			uint16_t ctrl = pci_read_config16(dev, pm + PCI_PM_CTRL);
			printk(BIOS_DEBUG, "Vermeer: %s PMCSR %04x\n", dev_path(dev), ctrl);
			if (ctrl != 0xffff && (ctrl & PCI_PM_CTRL_STATE_MASK)) {
				/* PME status is write-one-to-clear; preserve it. */
				ctrl &= ~(PCI_PM_CTRL_STATE_MASK | PCI_PM_CTRL_PME_STATUS);
				pci_write_config16(dev, pm + PCI_PM_CTRL, ctrl);
				mdelay(10);
				printk(BIOS_INFO, "Vermeer: %s D0 requested, PMCSR %04x\n",
				       dev_path(dev), pci_read_config16(dev, pm + PCI_PM_CTRL));
			}
		}
		const struct resource *res = probe_resource(dev, PCI_BASE_ADDRESS_0);
		if (!res || !(res->flags & IORESOURCE_ASSIGNED) || !res->base ||
		    res->base >= 4ULL * GiB)
			continue;
		const uint16_t cmd = pci_read_config16(dev, PCI_COMMAND);
		if (!(cmd & PCI_COMMAND_MEMORY))
			continue;
		printk(BIOS_INFO, "Vermeer: %s class %06x BAR0 %llx cmd %04x header %08x\n",
		       dev_path(dev), dev->class, res->base, cmd, read32p((uintptr_t)res->base));
		printk(BIOS_DEBUG, "Vermeer: %s PCI BAR0 readback %08x:%08x\n", dev_path(dev),
		       pci_read_config32(dev, PCI_BASE_ADDRESS_1),
		       pci_read_config32(dev, PCI_BASE_ADDRESS_0));
		const struct device *bridge = dev->upstream->dev;
		if (bridge && bridge->path.type == DEVICE_PATH_PCI)
			printk(BIOS_DEBUG, "Vermeer: parent %s cmd %04x mem base/limit %08x\n",
			       dev_path(bridge), pci_read_config16(bridge, PCI_COMMAND),
			       pci_read_config32(bridge, PCI_MEMORY_BASE));
	}
	/* After enumeration, report what the NVMe endpoint and its root port negotiated. */
	dbg_nvme_endpoint("post-scan");
	/* Compare the inherited APU IOHC bank with the adjacent bank, without writes. */
	static const uint32_t regs[] = { 0x13b002e0, 0x13b002e4, 0x13b102e0, 0x13b102e4 };
	for (size_t i = 0; i < ARRAY_SIZE(regs); i++)
		printk(BIOS_DEBUG, "Vermeer: SMN %08x = %08x\n", regs[i], smn_read32(regs[i]));
	/* Linux's root-bus SMN index/data pair is 60/64; compare it without data writes. */
	struct device *gnb = pcidev_on_root(0, 0);
	if (gnb) {
		const uint32_t saved_index = pci_read_config32(gnb, 0x60);
		static const uint32_t compare[] = { 0x3008101c, 0x13b102e0, 0x13b102f0 };
		for (size_t i = 0; i < ARRAY_SIZE(compare); i++) {
			pci_write_config32(gnb, 0x60, compare[i]);
			printk(BIOS_DEBUG, "Vermeer: SMN60 %08x = %08x; SMNb8 = %08x\n",
			       compare[i], pci_read_config32(gnb, 0x64), smn_read32(compare[i]));
		}
		pci_write_config32(gnb, 0x60, saved_index);
	}
}

BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_ENTRY, vermeer_check_io_decode, NULL);
