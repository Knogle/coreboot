/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Stock 1.J5 AmdCcxZen3Dxe core table, recovered by emulating stock DXE
 * (tools/emuc, 2026-11-04). Stock asks the SMU for 23 values (MP1 message 0x09,
 * argument = index 0..0x16) and then, on every core (AmdCcxZen3Dxe +0x24d0):
 *
 *     C0011074 = 0
 *     for i in 0..22: C0011076 = i; C0011077 = table[i]
 *     C0011074 = old | BIT(63)
 *
 * It also writes C00110DF = 0x40068c. Neither coreboot nor the earlier MSR sweep
 * (stock final MSR values on the BSP only) reproduced the indexed table. This is
 * a candidate for "no core accepts maskable interrupts"; it runs after MP init and
 * is followed by an interrupt probe.
 */

#include <amdblocks/smu.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/x86/lapic.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/msr.h>
#include <soc/irq_probe.h>
#include <soc/smu.h>
#include <types.h>

#define SMC_MSG_CCX_TABLE	0x09
#define CCX_TABLE_ENTRIES	23
#define MSR_CCX_TABLE_CTL	0xc0011074
#define MSR_CCX_TABLE_IDX	0xc0011076
#define MSR_CCX_TABLE_DATA	0xc0011077
#define MSR_C00110DF		0xc00110df

static uint64_t table[CCX_TABLE_ENTRIES];
static bool table_valid;
static uint32_t done_mask;

static void program_core(void *unused)
{
	msr_t ctl = rdmsr(MSR_CCX_TABLE_CTL);
	const msr_t zero = { .lo = 0, .hi = 0 };

	wrmsr(MSR_CCX_TABLE_CTL, zero);
	for (unsigned int i = 0; i < CCX_TABLE_ENTRIES; i++) {
		const msr_t idx = { .lo = i, .hi = 0 };
		const msr_t data = { .lo = (uint32_t)table[i], .hi = (uint32_t)(table[i] >> 32) };
		wrmsr(MSR_CCX_TABLE_IDX, idx);
		wrmsr(MSR_CCX_TABLE_DATA, data);
	}
	ctl.hi |= 0x80000000;
	wrmsr(MSR_CCX_TABLE_CTL, ctl);

	const msr_t df = { .lo = 0x0040068c, .hi = 0 };
	wrmsr(MSR_C00110DF, df);

	const unsigned int id = lapicid();
	if (id < 32)
		__atomic_or_fetch(&done_mask, 1u << id, __ATOMIC_SEQ_CST);
}

static void vermeer_ccx_table(void *unused)
{
	msr_t ctl = rdmsr(MSR_CCX_TABLE_CTL);
	printk(BIOS_INFO, "Vermeer CCX table: before C0011074 %08x%08x C00110DF %08x%08x\n",
	       ctl.hi, ctl.lo, rdmsr(MSR_C00110DF).hi, rdmsr(MSR_C00110DF).lo);

	table_valid = true;
	for (unsigned int i = 0; i < CCX_TABLE_ENTRIES; i++) {
		struct smu_payload p = { .msg = { i } };
		const int32_t resp = send_smu_message_raw(SMC_MSG_CCX_TABLE, &p);
		table[i] = p.msg[0] | ((uint64_t)p.msg[1] << 32);
		printk(BIOS_INFO, "Vermeer CCX table: SMU 0x09 [%2u] resp %d args %08x %08x %08x %08x %08x %08x\n",
		       i, resp, p.msg[0], p.msg[1], p.msg[2], p.msg[3], p.msg[4], p.msg[5]);
		if (resp != 1)
			table_valid = false;
	}
	if (!table_valid) {
		printk(BIOS_ERR, "Vermeer CCX table: SMU did not answer every request, not programming\n");
		return;
	}

	vermeer_irq_probe("before CCX table");
	if (mp_run_on_all_cpus(program_core, NULL) != CB_SUCCESS)
		printk(BIOS_ERR, "Vermeer CCX table: mp_run_on_all_cpus failed\n");
	ctl = rdmsr(MSR_CCX_TABLE_CTL);
	printk(BIOS_INFO, "Vermeer CCX table: programmed, cores %08x, C0011074 %08x%08x C00110DF %08x%08x\n",
	       done_mask, ctl.hi, ctl.lo, rdmsr(MSR_C00110DF).hi, rdmsr(MSR_C00110DF).lo);
	vermeer_irq_probe("after CCX table");
}

BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_EXIT, vermeer_ccx_table, NULL);
