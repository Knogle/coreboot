/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Replay of the stock 1.J5 AmdCcxZen3Pei MSR write sequence (emulated stock
 * boot, tools/emuc writes n 59884..59913, 2026-11-04) on every core, in order and
 * including the set-then-clear pulses (C0010400 bit 12, C00110E5 bit 62,
 * C00110E7 bit 3) that a "write the final value" sweep cannot reproduce.
 * Followed by the PEI-only SMU messages coreboot never sends (0x31, 0x0d x12).
 *
 * Observation it targets: with IF=1 a pending LAPIC interrupt is never taken
 * while the core executes, but `sti; hlt` takes it at once.
 */

#include <amdblocks/smu.h>
#include <arch/cpu.h>
#include <bootstate.h>
#include <smp/node.h>
#include <console/console.h>
#include <cpu/x86/lapic.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/msr.h>
#include <soc/iomap.h>
#include <soc/irq_probe.h>
#include <soc/smu.h>
#include <option.h>
#include <types.h>

static const struct { uint32_t idx; uint64_t val; } seq[] = {
	{ 0xc0010015, 0x00000001c9000011ULL },
	{ 0xc0010400, 0x0000000000381000ULL },
	{ 0xc0010400, 0x0000000000380000ULL },
	{ 0xc0010402, 0x0000000000000008ULL },
	{ 0xc0010406, 0x0000000000000040ULL },
	{ 0xc00110dc, 0x00003030111ef657ULL },
	{ 0xc00110de, 0x000000000000004dULL },
	{ 0xc0011020, 0x0004480000000000ULL },
	{ 0xc0011021, 0x00180002000000c0ULL },
	{ 0xc0011029, 0x0219000310208002ULL },
	{ 0xc001102a, 0x0000000000038080ULL },
	{ 0xc001102c, 0x0400000000000000ULL },
	{ 0xc001102d, 0x0000001800000000ULL },
	{ 0xc001102e, 0x0000000000000060ULL },
	{ 0xc00110e2, 0x00022afa00080018ULL },
	{ 0xc00110e5, 0x5300000044002100ULL },
	{ 0xc00110e5, 0x1300000044002100ULL },
	{ 0xc00110e7, 0x0000000000000088ULL },
	{ 0xc00110e7, 0x0000000000000080ULL },
	{ 0xc00110e8, 0x0000000001a1aff3ULL },
	{ 0xc00110e9, 0x0000000001f22801ULL },
	{ 0xc00110ea, 0x000000000766a000ULL },
	{ 0xc0011093, 0x000000006071f6ecULL },
	{ 0xc0011097, 0x000000000020532fULL },
};


/*
 * Masked CCX PEI register table (VERMEER_CCX_MASKED_TABLE), copied from the ASRock
 * Rack B565D4-V1L AM4 port (github.com/Knogle, vermeer/vermeer_cpu.c, GPL-2.0):
 * new = (old & ~mask) | data. Rows 0..8 apply to every thread, 9..28 to thread 0
 * of each core, 29..30 to the first core of each CCX. Unlike the full-value
 * sequence above it keeps the chip's own bits (C0011093/97, C00110E8/EA hold
 * per-part values).
 */
static const struct { uint32_t idx; uint64_t data, mask; } masked[] = {
	{ 0xc0010015, 0x0000000008000000ULL, 0x0000000008000000ULL },
	{ 0xc0010015, 0x0000000100000000ULL, 0x0000000100000000ULL },
	{ 0xc0010400, 0x0000000000381000ULL, 0x0000000000381000ULL },
	{ 0xc0010400, 0x0000000000000000ULL, 0x0000000000001004ULL },
	{ 0xc0010402, 0x0000000000000008ULL, 0x0000000000000008ULL },
	{ 0xc0010406, 0x0000000000000040ULL, 0x0000000000000040ULL },
	{ 0xc0011002, 0x0000000000000000ULL, 0x0000000000000810ULL },
	{ 0xc00110dc, 0x0000000000000000ULL, 0x0000000000400000ULL },
	{ 0xc00110de, 0x0000000000000000ULL, 0x0000000000000010ULL },
	{ 0xc0011020, 0x0004400000000000ULL, 0x001c400000000000ULL },
	{ 0xc0011020, 0x0000080000000000ULL, 0x0000080000000000ULL },
	{ 0xc0011021, 0x0018000000000000ULL, 0x0038000000000000ULL },
	{ 0xc0011021, 0x0000000000000080ULL, 0x0006000000000180ULL },
	{ 0xc0011029, 0x0000000310000000ULL, 0x0000000310000000ULL },
	{ 0xc0011029, 0x0001000000000000ULL, 0x0001000000000000ULL },
	{ 0xc001102a, 0x0000000000018080ULL, 0x0000000000018080ULL },
	{ 0xc001102c, 0x0400000000000000ULL, 0x0400000000000000ULL },
	{ 0xc001102d, 0x0200800800000000ULL, 0x0200801800000000ULL },
	{ 0xc001102d, 0x0000001800000000ULL, 0x0218801800000000ULL },
	{ 0xc001102e, 0x0000000000000000ULL, 0x000000000000001cULL },
	{ 0xc001102e, 0x0000000000000060ULL, 0x0000000000004062ULL },
	{ 0xc00110e2, 0x0002000000080018ULL, 0x0002000100080018ULL },
	{ 0xc00110e5, 0x5300000040002000ULL, 0x5300000040002000ULL },
	{ 0xc00110e5, 0x0000000004002100ULL, 0x4100040004002100ULL },
	{ 0xc00110e7, 0x0000000000000088ULL, 0x0000000000000088ULL },
	{ 0xc00110e7, 0x0000000000000000ULL, 0x0000000000000008ULL },
	{ 0xc00110e8, 0x0000000000000ff0ULL, 0x0000000000000ff0ULL },
	{ 0xc00110e9, 0x0000000001000000ULL, 0x0000000001000000ULL },
	{ 0xc00110ea, 0x0000000000400000ULL, 0x0000000000c000f0ULL },
	{ 0xc0011093, 0x0000000000501680ULL, 0x0000000000dc1f80ULL },
	{ 0xc0011097, 0x0000000000001106ULL, 0x00000000000011c6ULL },
};

static uint32_t masked_bad_mask, masked_cpus;
static unsigned int masked_sel[64], masked_chg[64], masked_ok[64];
static uint8_t masked_apic[64];

static void apply_masked(void)
{
	const struct cpuid_result topo = cpuid(0x8000001e);
	const uint32_t id = cpuid(1).ebx >> 24;
	const uint32_t threads = ((topo.ebx >> 8) & 0xff) + 1;
	unsigned int sel = 0, chg = 0, ok = 0;

	for (size_t row = 0; row < ARRAY_SIZE(masked); row++) {
		if ((row >= 9 && row < 29 && id % threads) ||
		    (row >= 29 && (id & (threads > 1 ? 15U : 7U))))
			continue;
		msr_t v = rdmsr(masked[row].idx);
		const uint64_t want = (v.raw & ~masked[row].mask) | masked[row].data;
		if (want != v.raw) {
			v.raw = want;
			wrmsr(masked[row].idx, v);
			chg++;
		}
		sel++;
		ok += (rdmsr(masked[row].idx).raw & masked[row].mask) == masked[row].data;
	}
	const unsigned int slot = __atomic_fetch_add(&masked_cpus, 1, __ATOMIC_SEQ_CST);
	if (slot < 64) {
		masked_sel[slot] = sel;
		masked_chg[slot] = chg;
		masked_ok[slot] = ok;
		masked_apic[slot] = id;
		if (ok != sel)
			__atomic_or_fetch(&masked_bad_mask, slot < 32 ? 1u << slot : 0, __ATOMIC_SEQ_CST);
	}
}

static void report_masked(void)
{
	unsigned int sel = 0, chg = 0, ok = 0;
	for (unsigned int i = 0; i < masked_cpus && i < 64; i++) {
		sel += masked_sel[i];
		chg += masked_chg[i];
		ok += masked_ok[i];
		if (masked_ok[i] != masked_sel[i])
			printk(BIOS_ERR, "CCX masked table: APIC %u: %u of %u rows did not keep their "
			       "bits\n", masked_apic[i], masked_sel[i] - masked_ok[i], masked_sel[i]);
	}
	printk(masked_bad_mask ? BIOS_ERR : BIOS_INFO, "CCX masked table: %u CPUs, %u rows "
	       "selected, %u changed, %u exact -> %s\n", masked_cpus, sel, chg, ok,
	       masked_bad_mask ? "SOME ROWS DID NOT APPLY" : "all applied");
}

/*
 * VERMEER_CCX_STOCK_DXE: the AmdCcxZen3Dxe MSR writes (emulated stock boot,
 * writes n 63836..63842), each one checked against the stock 1.J5 final value
 * (analysis/state-1.J5-2026-11-02-235310/msr-cpu0-all.txt):
 *   C0010296 080808 -> 484848   core C6 enable bits (thread 0 of each core)
 *   C0010073 410 -> 413         C-state I/O base, _CST C2 at 414 like stock
 *   C0011023 |= bit 49          stock 0002000000000000
 *   C00110DF |= bit 36          stock 000000100040068c; this is what reports FSRM
 *                               (CPUID 7 EDX bit 4, tested live 2026-11-05 22:40)
 *   C0011000 8000 -> 0          stock writes 0
 */
static const struct { uint32_t idx; uint64_t clear, set, want_mask, want; bool core; }
stock_dxe[] = {
	{ 0xc0010296, 0, 0x404040, ~0ULL, 0x484848, true },
	{ 0xc0010073, 0xffff, ACPI_CSTATE_CONTROL, 0xffff, 0x413, false },
	{ 0xc0011023, 0, (1ULL << 49), (1ULL << 49), (1ULL << 49), false },
	{ 0xc00110df, 0, (1ULL << 36), ~0ULL, 0x000000100040068cULL, false },
	{ 0xc0011000, ~0ULL, 0, ~0ULL, 0, false },
};
static uint32_t dxe_bad_rows, dxe_cpus;
static bool dxe_core_c6 = true;	/* setup option cpu_core_c6, read on the BSP */
static uint64_t dxe_before[ARRAY_SIZE(stock_dxe)], dxe_after[ARRAY_SIZE(stock_dxe)];

static void apply_stock_dxe(bool log)
{
	const uint32_t threads = ((cpuid_ebx(0x8000001e) >> 8) & 0xff) + 1;
	const bool thread0 = !((cpuid_ebx(1) >> 24) % threads);

	for (size_t i = 0; i < ARRAY_SIZE(stock_dxe); i++) {
		if (stock_dxe[i].core && (!thread0 || !dxe_core_c6))
			continue;
		msr_t v = rdmsr(stock_dxe[i].idx);
		const uint64_t old = v.raw;
		v.raw = (v.raw & ~stock_dxe[i].clear) | stock_dxe[i].set;
		if (v.raw != old)
			wrmsr(stock_dxe[i].idx, v);
		const uint64_t now = rdmsr(stock_dxe[i].idx).raw;
		if ((now & stock_dxe[i].want_mask) != stock_dxe[i].want)
			__atomic_or_fetch(&dxe_bad_rows, 1u << i, __ATOMIC_SEQ_CST);
		if (log) {
			dxe_before[i] = old;
			dxe_after[i] = now;
		}
	}
	__atomic_fetch_add(&dxe_cpus, 1, __ATOMIC_SEQ_CST);
}

static void report_stock_dxe(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(stock_dxe); i++)
		printk((dxe_bad_rows >> i) & 1 ? BIOS_ERR : BIOS_INFO,
		       "CCX stock DXE: %08x BSP %016llx -> %016llx, stock %016llx -> %s\n",
		       stock_dxe[i].idx, (unsigned long long)dxe_before[i],
		       (unsigned long long)dxe_after[i], (unsigned long long)stock_dxe[i].want,
		       (dxe_bad_rows >> i) & 1 ? "MISMATCH on some CPU" : "match on all CPUs");
	printk(BIOS_INFO, "CCX stock DXE: applied on %u CPUs, CPUID 7 EDX %08x (FSRM %s)\n",
	       dxe_cpus, cpuid_ext(7, 0).edx, cpuid_ext(7, 0).edx & BIT(4) ? "on" : "OFF");
}

static uint32_t done_mask;
static uint64_t before[ARRAY_SIZE(seq)], after[ARRAY_SIZE(seq)];

static void apply(void *bsp_log)
{
	if (CONFIG(VERMEER_CCX_MASKED_TABLE))
		apply_masked();
	for (size_t i = 0; !CONFIG(VERMEER_CCX_MASKED_TABLE) && i < ARRAY_SIZE(seq); i++) {
		const msr_t m = { .lo = (uint32_t)seq[i].val, .hi = seq[i].val >> 32 };
		if (bsp_log) {
			const msr_t b = rdmsr(seq[i].idx);
			before[i] = b.lo | (uint64_t)b.hi << 32;
		}
		wrmsr(seq[i].idx, m);
		if (bsp_log) {
			const msr_t a = rdmsr(seq[i].idx);
			after[i] = a.lo | (uint64_t)a.hi << 32;
		}
	}
	/*
	 * CPUID Fn7 EBX override: stock ends with 219c95a9, coreboot left 219c9db9,
	 * i.e. HLE (bit 4) and RTM (bit 11) advertised. Zen 3 has no TSX: glibc picks
	 * its RTM string routines and init dies with SIGILL (2026-11-04 21:49).
	 */
	msr_t f7 = rdmsr(0xc0011002);
	f7.lo &= ~(BIT(4) | BIT(11));
	/*
	 * Stock AmdCcxZen3Pei writes exactly 219c97a9 here (emulated stock boot,
	 * write n 59890): besides HLE/RTM off it sets bit 9, ERMS. Without it Linux
	 * loses "erms" and "fsrm" (fast rep movsb, 2026-11-05 22:35 diff vs stock).
	 */
	f7.lo |= BIT(9);
	wrmsr(0xc0011002, f7);
	if (bsp_log)
		printk(BIOS_INFO, "CCX PEI seq: C0011002 (CPUID 7 EBX) now %08x, stock 219c97a9 -> %s\n",
		       rdmsr(0xc0011002).lo, rdmsr(0xc0011002).lo == 0x219c97a9 ? "match" : "DIFFERS");

	if (CONFIG(VERMEER_CCX_STOCK_DXE))
		apply_stock_dxe(bsp_log != NULL);

	const unsigned int id = lapicid();
	if (id < 32)
		__atomic_or_fetch(&done_mask, 1u << id, __ATOMIC_SEQ_CST);
}

static void ap_apply(void *unused)
{
	/* mp_run_on_all_cpus_synchronously() also runs on the BSP, already done */
	if (CONFIG(VERMEER_CCX_MASKED_TABLE) && boot_cpu())
		return;
	apply(NULL);
}

static void smu(uint32_t msg, uint32_t arg0)
{
	struct smu_payload p = { .msg = { arg0 } };
	const int32_t resp = send_smu_message_raw(msg, &p);
	printk(BIOS_INFO, "CCX PEI seq: SMU %02x(%x) -> resp %d args %08x %08x %08x %08x\n",
	       msg, arg0, resp, p.msg[0], p.msg[1], p.msg[2], p.msg[3]);
}

static void apply_masked_cpu(void *unused)
{
	apply_masked();
}

/* H.40 enables core C6 once per physical core in AmdCcxZen3Dxe. */
static void enable_core_c6(void *unused)
{
	const unsigned int threads = ((cpuid_ebx(0x8000001e) >> 8) & 0xff) + 1;

	if ((cpuid_ebx(1) >> 24) % threads == 0)
		msr_set(0xc0010296, BIT(6) | BIT(14) | BIT(22));
}

static void ccx_pei_seq(void *unused)
{
	if (CONFIG(VERMEER_CCX_MASKED_ONLY)) {
		if (cpuid_eax(1) != 0x00a20f12 || cpuid_eax(0x80000001) != 0x00a20f12) {
			printk(BIOS_WARNING, "CCX masked table: unexpected CPU, skipping\n");
			return;
		}

		/* The MP helper calls the BSP first and then each AP exactly once. */
		if (mp_run_on_all_cpus_synchronously(apply_masked_cpu, NULL) != CB_SUCCESS)
			printk(BIOS_ERR, "CCX masked table: AP dispatch failed\n");
		report_masked();
		if (get_uint_option("cpu_core_c6", 1) &&
		    mp_run_on_all_cpus_synchronously(enable_core_c6, NULL) != CB_SUCCESS)
			printk(BIOS_WARNING, "Core C6 setup incomplete\n");
		return;
	}

	dxe_core_c6 = get_uint_option("cpu_core_c6", 1);
	printk(BIOS_INFO, "CCX stock DXE: core C6 %s (setup option)\n",
	       dxe_core_c6 ? "enabled" : "DISABLED, C0010296 left at reset value");
	vermeer_irq_probe("before stock CCX PEI MSR sequence");

	/* BSP first, logging every step, then probe before touching the APs */
	apply((void *)1);
	for (size_t i = 0; !CONFIG(VERMEER_CCX_MASKED_TABLE) && i < ARRAY_SIZE(seq); i++)
		printk(BIOS_INFO, "CCX PEI seq: %08x %016llx -> wrote %016llx read %016llx\n",
		       seq[i].idx, (unsigned long long)before[i], (unsigned long long)seq[i].val,
		       (unsigned long long)after[i]);
	vermeer_irq_probe("after stock CCX PEI MSR sequence (BSP)");

	if (mp_run_on_all_cpus_synchronously(ap_apply, NULL) != CB_SUCCESS)
		printk(BIOS_ERR, "CCX PEI seq: AP run failed\n");
	printk(BIOS_INFO, "CCX PEI seq: cores done %08x\n", done_mask);
	if (CONFIG(VERMEER_CCX_MASKED_TABLE))
		report_masked();
	if (CONFIG(VERMEER_CCX_STOCK_DXE))
		report_stock_dxe();
	vermeer_irq_probe("after stock CCX PEI MSR sequence (all cores)");

	smu(0x31, 0);
	vermeer_irq_probe("after SMU 0x31");
	for (uint32_t i = 0; i < 12; i++)
		smu(0x0d, i);
	vermeer_irq_probe("after SMU 0x0d x12");
	vermeer_irq_events("ramstage");
}

BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_EXIT, ccx_pei_seq, NULL);
