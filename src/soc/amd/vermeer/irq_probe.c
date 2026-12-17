/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Bisect where maskable interrupt delivery breaks.
 *
 * edk2 showed that no core accepts a fixed LAPIC interrupt (timer or self-IPI): it
 * stays in IRR with ISR empty, TPR/PPR 0, EFLAGS.IF 1, GIF 1, xAPIC or x2APIC, BSP or
 * AP, while an NMI is accepted. This probe runs the same test in coreboot's own
 * stages: a private IDT (exception entries copied from the current IDT, a counting
 * handler for vector 0x20, a counting catch-all for 0x21-0xff), the LAPIC timer
 * periodic on vector 0x20 for ~20 ms with IF=1, then a fixed self-IPI. Everything
 * is restored afterwards.
 */

#include <amdblocks/smn.h>
#include <arch/cpu.h>
#include <arch/io.h>
#include <soc/pci_windows.h>
#include <console/console.h>
#include <cpu/x86/msr.h>
#include <cpu/x86/tsc.h>
#include <device/mmio.h>
#include <soc/irq_probe.h>
#include <stdio.h>
#include <string.h>
#include <types.h>

#define LAPIC		0xfee00000
#define PROBE_VECTOR	0x20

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

volatile uint32_t vermeer_irqp_count[256];
volatile uint32_t vermeer_irqp_hits;
volatile uint32_t vermeer_irqp_others;

/*
 * One 32-byte stub per vector 0x20-0xff: count, LAPIC EOI, and for the 8259
 * range (0x30-0x3f) also a PIC EOI, so every accepted interrupt is attributed
 * to its vector.
 */
void vermeer_irqp_stubs(void);
asm(
	".pushsection .text\n"
	".balign 32\n"
	".global vermeer_irqp_stubs\n"
	"vermeer_irqp_stubs:\n"
	".set .Lvector, 0x20\n"
	".rept 0x100 - 0x20\n"
	"	incl	vermeer_irqp_count + .Lvector * 4\n"
	"	movl	$0, 0xfee000b0\n"
	"	.if .Lvector >= 0x30 && .Lvector < 0x40\n"
	"	pushl	%eax\n"
	"	movb	$0x20, %al\n"
	"	outb	%al, $0x20\n"
	"	.if .Lvector >= 0x38\n"
	"	outb	%al, $0xa0\n"
	"	.endif\n"
	"	popl	%eax\n"
	"	.endif\n"
	"	iret\n"
	"	.balign 32\n"
	"	.set .Lvector, .Lvector + 1\n"
	".endr\n"
	".popsection\n");

static struct idt_gate probe_idt[256] __aligned(16);

static void set_gate(unsigned int vec, void (*fn)(void), uint16_t cs)
{
	const uint32_t addr = (uint32_t)(uintptr_t)fn;
	probe_idt[vec].off_lo = addr & 0xffff;
	probe_idt[vec].sel = cs;
	probe_idt[vec].zero = 0;
	probe_idt[vec].type = 0x8e;
	probe_idt[vec].off_hi = addr >> 16;
}

static void spin_cycles(uint64_t cycles)
{
	const uint64_t start = rdtscll();
	while (rdtscll() - start < cycles)
		;
}

#if ENV_RAMSTAGE
volatile uint32_t vermeer_irqp_last_timer, vermeer_irqp_last_ipi, vermeer_irqp_last_events;
#endif

void vermeer_irq_probe(const char *where)
{
	struct idt_ptr old, new;
	uint16_t cs;
	const msr_t apic_base = rdmsr(0x1b);
	bool enabled_here = false;

	if (apic_base.lo & (1 << 10)) {
		printk(BIOS_INFO, "IRQ probe %s: APIC_BASE %08x in x2APIC mode, skipped\n",
		       where, apic_base.lo);
		return;
	}
	/* Early stages run with the APIC globally disabled: enable it for the test only. */
	if (!(apic_base.lo & (1 << 11))) {
		msr_t on = apic_base;
		on.lo = (on.lo & 0xfff) | LAPIC | (1 << 11);
		wrmsr(0x1b, on);
		enabled_here = true;
	}

	asm volatile("sidt %0" : "=m"(old));
	asm volatile("mov %%cs, %0" : "=r"(cs));
	memset(probe_idt, 0, sizeof(probe_idt));
	if (old.base && old.limit >= 32 * sizeof(struct idt_gate) - 1)
		memcpy(probe_idt, (void *)(uintptr_t)old.base, 32 * sizeof(struct idt_gate));
	for (unsigned int v = 0x20; v < 256; v++)
		set_gate(v, (void (*)(void))((uintptr_t)vermeer_irqp_stubs + 32 * (v - 0x20)), cs);

	const uint32_t svr = read32p(LAPIC + 0xf0);
	const uint32_t tpr = read32p(LAPIC + 0x80);
	const uint32_t lvt = read32p(LAPIC + 0x320);
	const uint32_t dcr = read32p(LAPIC + 0x3e0);
	const uint32_t lint0 = read32p(LAPIC + 0x350);

	new.limit = sizeof(probe_idt) - 1;
	new.base = (uint32_t)(uintptr_t)probe_idt;
	memset((void *)vermeer_irqp_count, 0, sizeof(vermeer_irqp_count));

	asm volatile("cli");
	asm volatile("lidt %0" : : "m"(new));
	write32p(LAPIC + 0xf0, svr | 0x1ff);
	write32p(LAPIC + 0x80, 0);
	write32p(LAPIC + 0x350, lint0 | (1 << 16));

	/* 1) LAPIC timer, periodic, ~1 ms at a 100 MHz APIC clock, for ~20 ms. */
	write32p(LAPIC + 0x3e0, 0xb);
	write32p(LAPIC + 0x320, 0x20000 | PROBE_VECTOR);
	write32p(LAPIC + 0x380, 100000);
	asm volatile("sti");
	spin_cycles(68000000ULL);
	asm volatile("cli");
	const uint32_t timer_hits = vermeer_irqp_count[PROBE_VECTOR];
	uint32_t timer_counts[256];
	memcpy(timer_counts, (void *)vermeer_irqp_count, sizeof(timer_counts));
	const uint32_t irr1_t = read32p(LAPIC + 0x210), isr1_t = read32p(LAPIC + 0x110);
	const uint32_t ppr = read32p(LAPIC + 0xa0);
	write32p(LAPIC + 0x320, 0x10000 | PROBE_VECTOR);
	write32p(LAPIC + 0x380, 0);

	/* 2) Fixed self-IPI on the same vector. */
	memset((void *)vermeer_irqp_count, 0, sizeof(vermeer_irqp_count));
	write32p(LAPIC + 0x300, 0x44000 | PROBE_VECTOR);
	asm volatile("sti");
	spin_cycles(3400000ULL);
	asm volatile("cli");
	const uint32_t ipi_hits = vermeer_irqp_count[PROBE_VECTOR];
	const uint32_t irr1_i = read32p(LAPIC + 0x210);

	/* Clear anything left pending so a later stage starts clean. */
	for (int i = 0; i < 8 && (read32p(LAPIC + 0x210) & 1); i++) {
		asm volatile("sti; nop; nop; cli");
	}

	write32p(LAPIC + 0x320, lvt);
	write32p(LAPIC + 0x3e0, dcr);
	write32p(LAPIC + 0x350, lint0);
	write32p(LAPIC + 0x80, tpr);
	write32p(LAPIC + 0xf0, svr);
	asm volatile("lidt %0" : : "m"(old));
	if (enabled_here)
		wrmsr(0x1b, apic_base);

	uint32_t others = 0;
	for (unsigned int v = 0x21; v < 256; v++)
		others += timer_counts[v];
#if ENV_RAMSTAGE
	vermeer_irqp_last_timer = timer_hits;
	vermeer_irqp_last_ipi = ipi_hits;
#endif
	printk(BIOS_INFO, "IRQ probe %s: timer hits %u (irr1 %x isr1 %x ppr %x), self-IPI hits %u "
	       "(irr1 %x), others %u, svr %x lint0 %x idt %x/%x apic_base %08x%s -> %s\n",
	       where, timer_hits, irr1_t, isr1_t, ppr, ipi_hits, irr1_i, others,
	       svr, lint0, old.base, old.limit, apic_base.lo,
	       enabled_here ? " (enabled for probe)" : "", timer_hits || ipi_hits ? "INTERRUPTS WORK" : "no interrupts");
	char vecs[160];
	size_t n = 0;
	vecs[0] = 0;
	for (unsigned int v = 0x20; v < 256 && n < sizeof(vecs) - 12; v++)
		if (timer_counts[v])
			n += snprintf(vecs + n, sizeof(vecs) - n, " %02x:%u", v, timer_counts[v]);
	printk(BIOS_INFO, "IRQ probe %s vectors during timer window:%s\n", where,
	       n ? vecs : " none");
	printk(BIOS_INFO, "IRQ probe %s regs: id %x ver %x apr %x ldr %x dfr %x esr %x icr %x lint1 %x\n",
	       where, read32p(LAPIC + 0x20) >> 24, read32p(LAPIC + 0x30), read32p(LAPIC + 0x90),
	       read32p(LAPIC + 0xd0), read32p(LAPIC + 0xe0), read32p(LAPIC + 0x280),
	       read32p(LAPIC + 0x300), read32p(LAPIC + 0x360));
}

#if ENV_RAMSTAGE
#include <bootstate.h>

static void probe_ramstage(void *unused)
{
	vermeer_irq_probe("ramstage start");
}
BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_ENTRY, probe_ramstage, NULL);

static void probe_devices(void *unused)
{
	vermeer_irq_probe("after device init");
}
BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_EXIT, probe_devices, NULL);

static void probe_payload(void *unused)
{
	vermeer_irq_probe("before payload");
}
BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_ENTRY, probe_payload, NULL);

#define PIC1_CMD	0x20
#define PIC1_DATA	0x21
#define PIC2_CMD	0xa0
#define PIC2_DATA	0xa1
#define PIT_CH0		0x40
#define PIT_CMD		0x43
#define PIC_BASE	0x30	/* keep the 8259 off the LAPIC probe vector 0x20 */

static uint8_t pic_read(uint16_t cmd, uint8_t ocw3)
{
	outb(ocw3, cmd);
	return inb(cmd);
}

static void pic_init(uint8_t master_mask)
{
	outb(0x11, PIC1_CMD);
	outb(0x11, PIC2_CMD);
	outb(PIC_BASE, PIC1_DATA);
	outb(PIC_BASE + 8, PIC2_DATA);
	outb(0x04, PIC1_DATA);
	outb(0x02, PIC2_DATA);
	outb(0x01, PIC1_DATA);
	outb(0x01, PIC2_DATA);
	outb(master_mask, PIC1_DATA);
	outb(0xff, PIC2_DATA);
	outb(0x20, PIC2_CMD);
	outb(0x20, PIC1_CMD);
}

static void pit_stop(void)
{
	outb(0x30, PIT_CMD);	/* ch0 mode 0, no count written: counter halts */
}

static void pit_100hz(void)
{
	outb(0x34, PIT_CMD);
	outb(0x9c, PIT_CH0);	/* 11932 -> ~100 Hz */
	outb(0x2e, PIT_CH0);
}

/*
 * Drive a real ExtINT: 8259 at 0x30/0x38 with IRQ0 unmasked, PIT ch0 at 100 Hz,
 * LINT0 = ExtINT. Every vector is counted separately (PIC vectors get a PIC EOI).
 * Afterwards the PIC is masked again and the PIT stopped.
 */
static void extint_test(const char *where)
{
	struct idt_ptr old, new;
	uint16_t cs;
	const msr_t apic_base = rdmsr(0x1b);

	asm volatile("sidt %0" : "=m"(old));
	asm volatile("mov %%cs, %0" : "=r"(cs));
	memset(probe_idt, 0, sizeof(probe_idt));
	if (old.base && old.limit >= 32 * sizeof(struct idt_gate) - 1)
		memcpy(probe_idt, (void *)(uintptr_t)old.base, 32 * sizeof(struct idt_gate));
	for (unsigned int v = 0x20; v < 256; v++)
		set_gate(v, (void (*)(void))((uintptr_t)vermeer_irqp_stubs + 32 * (v - 0x20)), cs);
	new.limit = sizeof(probe_idt) - 1;
	new.base = (uint32_t)(uintptr_t)probe_idt;

	asm volatile("cli");
	asm volatile("lidt %0" : : "m"(new));
	if (!(apic_base.lo & (1 << 11))) {
		msr_t on = apic_base;
		on.lo = (on.lo & 0xfff) | LAPIC | (1 << 11);
		wrmsr(0x1b, on);
	}
	const uint32_t svr = read32p(LAPIC + 0xf0);
	const uint32_t tpr = read32p(LAPIC + 0x80);
	const uint32_t lint0 = read32p(LAPIC + 0x350);
	write32p(LAPIC + 0xf0, svr | 0x1ff);
	write32p(LAPIC + 0x80, 0);
	write32p(LAPIC + 0x350, 0x700);
	pic_init(0xfe);
	pit_100hz();

	memset((void *)vermeer_irqp_count, 0, sizeof(vermeer_irqp_count));
	asm volatile("sti");
	spin_cycles(68000000ULL);
	asm volatile("cli");
	uint32_t counts[256];
	memcpy(counts, (void *)vermeer_irqp_count, sizeof(counts));
	const uint8_t irr = pic_read(PIC1_CMD, 0x0a), isr = pic_read(PIC1_CMD, 0x0b);
	const uint32_t airr1 = read32p(LAPIC + 0x210), aisr1 = read32p(LAPIC + 0x110);

	pit_stop();
	pic_init(0xff);
	write32p(LAPIC + 0x350, lint0 | (1 << 16));
	write32p(LAPIC + 0x80, tpr);
	write32p(LAPIC + 0xf0, svr);
	asm volatile("lidt %0" : : "m"(old));
	if (!(apic_base.lo & (1 << 11)))
		wrmsr(0x1b, apic_base);

	char vecs[160];
	size_t n = 0;
	vecs[0] = 0;
	for (unsigned int v = 0x20; v < 256 && n < sizeof(vecs) - 12; v++)
		if (counts[v])
			n += snprintf(vecs + n, sizeof(vecs) - n, " %02x:%u", v, counts[v]);
	printk(BIOS_INFO, "ExtINT probe %s: vectors%s (pic irr %02x isr %02x, apic irr1 %x isr1 %x) "
	       "-> %s\n", where, n ? vecs : " none", irr, isr, airr1, aisr1,
	       counts[PIC_BASE] ? "ExtINT WORKS" : "no ExtINT");
}

/*
 * IOHC::SB_LOCATION copied into the IOMMU L1/L2 copies (Oxide
 * milan_fabric_iohc_fch_link); both were 0 on our side, stock sets them.
 */
#define IOHC_SB_LOCATION	(0x13b1007cU + VERMEER_NBIO_SMN_OFFSET)
#define IOMMUL2_SB_LOCATION	(0x13f0112cU + VERMEER_NBIO_SMN_OFFSET)
#define IOMMUL1_IOAGR_SB_LOC	(0x15300024U + VERMEER_NBIO_SMN_OFFSET)

static void extint_sequence(void *unused)
{
	const uint32_t sb = smn_read32(IOHC_SB_LOCATION);
	smn_write32(IOMMUL2_SB_LOCATION, sb);
	smn_write32(IOMMUL1_IOAGR_SB_LOC, sb);
	printk(BIOS_INFO, "SB_LOCATION: iohc %08x -> iommul2 %08x l1-ioagr %08x\n", sb,
	       smn_read32(IOMMUL2_SB_LOCATION), smn_read32(IOMMUL1_IOAGR_SB_LOC));

	vermeer_irq_probe("A: after SB_LOCATION copy");
	pic_init(0xff);
	pit_stop();
	vermeer_irq_probe("B: 8259 at 0x30 masked, PIT stopped");
	extint_test("C");
	vermeer_irq_probe("D: after ExtINT test, 8259 masked, PIT stopped");
	extint_test("E");
	vermeer_irq_probe("F: after second ExtINT test");
}

BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_EXIT, extint_sequence, NULL);
#endif

#if ENV_RAMSTAGE
/*
 * Event matrix (2026-11-04): a pending fixed interrupt is taken on `sti; hlt` but
 * never while the core executes. Keep one self-IPI pending with IF=1 and try one
 * kind of instruction per test to find which events make the core accept it.
 */
#define EVT_LOOPS 200000

/*
 * The LAPIC timer runs periodic (~1 ms) on vector 0x20 for the whole matrix, so new
 * interrupts keep arriving; no test waits for an interrupt that may never come
 * (an unbounded `sti; hlt` with only a pending self-IPI hung the board, 13:40).
 */
static int evt_wait(const char *name, int kind)
{
	const uint32_t before = vermeer_irqp_count[PROBE_VECTOR];
	const uint64_t start = rdtscll();
	uint32_t a, b, c, d;
	asm volatile("sti");
	for (int i = 0; i < EVT_LOOPS && vermeer_irqp_count[PROBE_VECTOR] == before &&
	     rdtscll() - start < 34000000ULL; i++) {           /* <= ~10 ms */
		switch (kind) {
		case 0:
			asm volatile("nop");
			break;
		case 1:
			asm volatile("pause");
			break;
		case 2:
			asm volatile("lfence");
			break;
		case 3:
			asm volatile("mfence");
			break;
		case 4:
			a = 0;
			asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
			break;
		case 5:
			asm volatile("rdmsr" : "=a"(a), "=d"(d) : "c"(0x1b));
			break;
		case 6:
			asm volatile("inb $0x80, %%al" : "=a"(a));
			break;
		case 7:
			asm volatile("outb %%al, $0x80" : : "a"(0));
			break;
		case 8:
			asm volatile("mov %%cr2, %0\n\tmov %0, %%cr2" : "=r"(a));
			break;
		case 9:
			write32p(LAPIC + 0x80, 0); /* TPR = 0 */
			break;
		case 10:
			write32p(LAPIC + 0xb0, 0); /* EOI */
			break;
		case 11:
			asm volatile("int $0x21"); /* soft int + iret */
			break;
		case 12:
			if (i < 4)
				asm volatile("wbinvd");
			break;
		}
	}
	asm volatile("cli");
	const int taken = vermeer_irqp_count[PROBE_VECTOR] != before;
	printk(BIOS_INFO, "IRQ events: %-10s irr %u isr %u -> %s\n", name,
	       read32p(LAPIC + 0x210) & 1, read32p(LAPIC + 0x110) & 1, taken ? "TAKEN" : "not taken");
	return taken;
}

void vermeer_irq_events(const char *where)
{
	static const char *const names[] = { "nop", "pause", "lfence", "mfence", "cpuid",
		"rdmsr", "in 80", "out 80", "mov cr2", "TPR write", "EOI write", "int+iret",
		"wbinvd" };
	struct idt_ptr old, new;
	uint16_t cs;
	const msr_t apic_base = rdmsr(0x1b);

	if ((apic_base.lo & (1 << 10)) || !(apic_base.lo & (1 << 11))) {
		printk(BIOS_INFO, "IRQ events %s: APIC_BASE %08x not in enabled xAPIC mode, skipped\n",
		       where, apic_base.lo);
		return;
	}
	printk(BIOS_INFO, "IRQ events %s:\n", where);
	asm volatile("sidt %0" : "=m"(old));
	asm volatile("mov %%cs, %0" : "=r"(cs));
	memset(probe_idt, 0, sizeof(probe_idt));
	if (old.base && old.limit >= 32 * sizeof(struct idt_gate) - 1)
		memcpy(probe_idt, (void *)(uintptr_t)old.base, 32 * sizeof(struct idt_gate));
	for (unsigned int v = 0x20; v < 256; v++)
		set_gate(v, (void (*)(void))((uintptr_t)vermeer_irqp_stubs + 32 * (v - 0x20)), cs);
	const uint32_t svr = read32p(LAPIC + 0xf0);
	const uint32_t tpr = read32p(LAPIC + 0x80);
	new.limit = sizeof(probe_idt) - 1;
	new.base = (uint32_t)(uintptr_t)probe_idt;
	memset((void *)vermeer_irqp_count, 0, sizeof(vermeer_irqp_count));

	asm volatile("cli");
	asm volatile("lidt %0" : : "m"(new));
	write32p(LAPIC + 0xf0, svr | 0x1ff);
	write32p(LAPIC + 0x80, 0);
	const uint32_t lvt = read32p(LAPIC + 0x320), dcr = read32p(LAPIC + 0x3e0);
	write32p(LAPIC + 0x3e0, 0xb);
	write32p(LAPIC + 0x320, 0x20000 | PROBE_VECTOR);   /* periodic */
	write32p(LAPIC + 0x380, 100000);
	unsigned int n = 0;
	for (int k = 0; k < (int)ARRAY_SIZE(names); k++)
		n += evt_wait(names[k], k);
	write32p(LAPIC + 0x320, 0x10000 | PROBE_VECTOR);
	write32p(LAPIC + 0x380, 0);
	write32p(LAPIC + 0x320, lvt);
	write32p(LAPIC + 0x3e0, dcr);
	write32p(LAPIC + 0x80, tpr);
	write32p(LAPIC + 0xf0, svr);
	asm volatile("lidt %0" : : "m"(old));
	vermeer_irqp_last_events = n;
	printk(BIOS_INFO, "IRQ events %s: %u of %zu kinds took the interrupt\n", where, n,
	       ARRAY_SIZE(names));
}
#endif
