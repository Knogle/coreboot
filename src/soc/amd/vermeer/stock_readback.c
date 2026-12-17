/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Read back every register stock 1.J5 firmware writes during a full boot
 * (MSR / SMN / FCH+HPET+SPI+LAPIC MMIO / PCI config, taken from the emulated
 * stock boot by tools/gen_readback.py) and print those whose value differs
 * from stock's last write. Runs just before the payload, after everything
 * else coreboot does. MSRs are read on every core with a #GP-safe RDMSR.
 *
 *   RB msr <idx> stock <v> bsp <v> [cores-differing-from-stock n/N] [#GP on n]
 *   RB smn <addr> stock <v> now <v>
 *   RB mmio <addr>/<size> stock <v> now <v>
 *   RB pci <b:d.f+reg> stock <v> now <v>
 */

#include <amdblocks/smn.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/x86/lapic.h>
#include <cpu/x86/mp.h>
#include <device/mmio.h>
#include <device/pci_ops.h>
#include <smp/node.h>
#include <types.h>

#include "stock_readback_table.h"

#define RB_MAX_CPUS	32
#define N_MSR		ARRAY_SIZE(rb_msr)

struct idt_gate {
	uint16_t off_lo;
	uint16_t sel;
	uint8_t zero;
	uint8_t type;
	uint16_t off_hi;
} __packed;

struct idt_ptr {
	uint16_t limit;
	uint32_t base;
} __packed;

static struct idt_gate rb_idt[256] __aligned(8);
static uint64_t msr_val[RB_MAX_CPUS][N_MSR];
static uint8_t msr_gp[RB_MAX_CPUS][N_MSR];
static uint32_t cpus_seen, nslots;
static uint32_t slot_apic[RB_MAX_CPUS];

/* #GP: drop the error code, skip the 2-byte RDMSR, flag the fault in EBX. */
void vermeer_rb_gp(void);
asm(".section .text\n"
	".global vermeer_rb_gp\n"
	"vermeer_rb_gp:\n"
	"\taddl\t$4, %esp\n"
	"\taddl\t$2, (%esp)\n"
	"\tmovl\t$1, %ebx\n"
	"\txorl\t%eax, %eax\n"
	"\txorl\t%edx, %edx\n"
	"\tiret\n");

static bool rdmsr_safe(uint32_t idx, uint64_t *v)
{
	uint32_t lo, hi, fault;
	asm volatile("xorl %%ebx, %%ebx\n\trdmsr" : "=a"(lo), "=d"(hi), "=b"(fault) : "c"(idx));
	*v = lo | (uint64_t)hi << 32;
	return !fault;
}

static void read_msrs(void *unused)
{
	struct idt_ptr old, new;
	uint16_t cs;
	asm volatile("sidt %0" : "=m"(old));
	asm volatile("mov %%cs, %0" : "=r"(cs));
	new.base = (uintptr_t)rb_idt;
	new.limit = sizeof(rb_idt) - 1;

	const unsigned int me = __atomic_fetch_add(&nslots, 1, __ATOMIC_SEQ_CST);
	if (me >= RB_MAX_CPUS)
		return;
	slot_apic[me] = lapicid();
	asm volatile("cli");
	asm volatile("lidt %0" : : "m"(new));
	for (size_t i = 0; i < N_MSR; i++)
		msr_gp[me][i] = !rdmsr_safe(rb_msr[i].idx, &msr_val[me][i]);
	asm volatile("lidt %0" : : "m"(old));
	__atomic_or_fetch(&cpus_seen, 1u << me, __ATOMIC_SEQ_CST);
}

static void readback_msrs(void)
{
	struct idt_ptr old;
	uint16_t cs;
	asm volatile("sidt %0" : "=m"(old));
	asm volatile("mov %%cs, %0" : "=r"(cs));
	/* copy the current IDT (exceptions stay as they are) and hook #GP */
	memcpy(rb_idt, (void *)(uintptr_t)old.base, MIN((size_t)old.limit + 1, sizeof(rb_idt)));
	const uintptr_t gp = (uintptr_t)vermeer_rb_gp;
	rb_idt[13].off_lo = gp & 0xffff;
	rb_idt[13].off_hi = gp >> 16;
	rb_idt[13].sel = cs;
	rb_idt[13].zero = 0;
	rb_idt[13].type = 0x8e;

	if (mp_run_on_all_cpus_synchronously(read_msrs, NULL) != CB_SUCCESS) {
		printk(BIOS_ERR, "RB: mp_run_on_all_cpus failed, BSP only\n");
		read_msrs(NULL);
	}

	unsigned int ncpu = 0, diffs = 0;
	for (unsigned int c = 0; c < RB_MAX_CPUS; c++)
		ncpu += !!(cpus_seen & (1u << c));
	for (size_t i = 0; i < N_MSR; i++) {
		unsigned int bad = 0, gpn = 0;
		for (unsigned int c = 0; c < RB_MAX_CPUS; c++) {
			if (!(cpus_seen & (1u << c)))
				continue;
			gpn += msr_gp[c][i];
			bad += !msr_gp[c][i] && msr_val[c][i] != rb_msr[i].val;
		}
		if (!bad && !gpn)
			continue;
		diffs++;
		printk(BIOS_INFO, "RB msr %08x stock %016llx bsp %016llx cores-differing %u/%u",
		       rb_msr[i].idx, (unsigned long long)rb_msr[i].val,
		       (unsigned long long)msr_val[0][i], bad, ncpu);
		/* show the first AP value when it differs from the BSP */
		for (unsigned int c = 1; c < RB_MAX_CPUS; c++)
			if ((cpus_seen & (1u << c)) && msr_val[c][i] != msr_val[0][i]) {
				printk(BIOS_INFO, " apic%u %016llx", slot_apic[c],
				       (unsigned long long)msr_val[c][i]);
				break;
			}
		if (gpn)
			printk(BIOS_INFO, " #GP on %u", gpn);
		printk(BIOS_INFO, "\n");
	}
	printk(BIOS_INFO, "RB msr: %zu checked on %u cpus (slots %u, mask %08x, cpu_index %lu), %u differ\n",
	       N_MSR, ncpu, nslots, cpus_seen, cpu_index(), diffs);
}

static void stock_readback(void *unused)
{
	unsigned int d;

	printk(BIOS_INFO, "RB: stock readback start (%zu msr, %zu smn, %zu mmio, %zu pci)\n",
	       N_MSR, ARRAY_SIZE(rb_smn), ARRAY_SIZE(rb_mmio), ARRAY_SIZE(rb_pci));
	readback_msrs();

	d = 0;
	for (size_t i = 0; i < ARRAY_SIZE(rb_smn); i++) {
		const uint32_t v = smn_read32(rb_smn[i].addr);
		if (v != rb_smn[i].val) {
			printk(BIOS_INFO, "RB smn %08x stock %08x now %08x\n", rb_smn[i].addr, rb_smn[i].val, v);
			d++;
		}
	}
	printk(BIOS_INFO, "RB smn: %zu checked, %u differ\n", ARRAY_SIZE(rb_smn), d);

	d = 0;
	for (size_t i = 0; i < ARRAY_SIZE(rb_mmio); i++) {
		const uintptr_t a = rb_mmio[i].addr;
		const uint32_t v = rb_mmio[i].size == 4 ? read32p(a) :
				   rb_mmio[i].size == 2 ? read16p(a) : read8p(a);
		if (v != rb_mmio[i].val) {
			printk(BIOS_INFO, "RB mmio %08x/%u stock %08x now %08x\n", rb_mmio[i].addr,
			       rb_mmio[i].size, rb_mmio[i].val, v);
			d++;
		}
	}
	printk(BIOS_INFO, "RB mmio: %zu checked, %u differ\n", ARRAY_SIZE(rb_mmio), d);

	d = 0;
	for (size_t i = 0; i < ARRAY_SIZE(rb_pci); i++) {
		const pci_devfn_t dev = PCI_DEV(rb_pci[i].bus, rb_pci[i].dev, rb_pci[i].fn);
		const uint32_t v = pci_s_read_config32(dev, rb_pci[i].reg);
		if (v != rb_pci[i].val) {
			printk(BIOS_INFO, "RB pci %02x:%02x.%u+%03x stock %08x now %08x\n", rb_pci[i].bus,
			       rb_pci[i].dev, rb_pci[i].fn, rb_pci[i].reg, rb_pci[i].val, v);
			d++;
		}
	}
	printk(BIOS_INFO, "RB pci: %zu checked, %u differ\n", ARRAY_SIZE(rb_pci), d);
	printk(BIOS_INFO, "RB: done\n");
}

BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_BOOT, BS_ON_ENTRY, stock_readback, NULL);
