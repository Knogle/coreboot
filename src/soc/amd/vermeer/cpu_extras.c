/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * CPU features stock 1.J5 provides that the port lacked (2026-11-05), each with
 * read-back logging prefixed "Vermeer extras:" so a step that does not apply
 * cleanly is visible in the serial log:
 *
 *  - Brand string: Linux printed "AMD 19/21" (empty CPUID 0x80000002..4). Stock
 *    writes C0010030..35 from the name the SMU returns for message 0x0d. The same
 *    approach is used by the ASRock Rack B565D4-V1L AM4 port (github.com/Knogle).
 *  - CPPC: frequencies for the ACPI _CPC package (SOC_AMD_COMMON_BLOCK_ACPI_CPPC,
 *    MSR based, as on Cezanne) from the P-state MSRs, plus a per-core check of the
 *    CPPC capability MSRs that _CPC points at.
 *  - IOMMU: report what the IOMMU driver programmed (base, enable, capability).
 */

#include <amdblocks/cppc.h>
#include <amdblocks/cpu.h>
#include <amdblocks/smu.h>
#include <arch/cpu.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/amd/msr.h>
#include <cpu/x86/lapic.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/msr.h>
#include <device/pci_ops.h>
#include <device/device.h>
#include <soc/msr.h>
#include <soc/smu.h>
#include <string.h>
#include <types.h>

#define MAX_CPUS		64
#define BRAND_MSR_BASE		0xc0010030
#define BRAND_MSRS		6
#define SMC_MSG_GET_NAME	0x0d

/* ---------------------------------------------------------------- brand */

static uint64_t brand[BRAND_MSRS];
static uint32_t brand_bad_mask;	/* bit per CPU slot whose read-back differed */
static uint32_t brand_done;

static void brand_write(void *unused)
{
	const unsigned int slot = __atomic_fetch_add(&brand_done, 1, __ATOMIC_SEQ_CST);
	bool ok = true;

	for (unsigned int i = 0; i < BRAND_MSRS; i++) {
		const msr_t v = { .lo = (uint32_t)brand[i], .hi = brand[i] >> 32 };
		wrmsr(BRAND_MSR_BASE + i, v);
		const msr_t r = rdmsr(BRAND_MSR_BASE + i);
		ok &= r.lo == v.lo && r.hi == v.hi;
	}
	if (!ok && slot < 32)
		__atomic_or_fetch(&brand_bad_mask, 1u << slot, __ATOMIC_SEQ_CST);
}

static void set_brand_string(void)
{
	char name[49] = { 0 };
	uint32_t words[12];

	for (unsigned int i = 0; i < 12; i++) {
		struct smu_payload p = { .msg = { i } };
		const int32_t resp = send_smu_message_raw(SMC_MSG_GET_NAME, &p);
		if (resp != 1) {
			printk(BIOS_ERR, "Vermeer extras: brand: SMU 0x0d(%u) failed, resp %d; "
			       "brand string left unchanged\n", i, resp);
			return;
		}
		words[i] = p.msg[0];
	}
	memcpy(name, words, 48);
	for (unsigned int i = 0; i < 48 && name[i]; i++)
		if (name[i] < 0x20 || name[i] > 0x7e) {
			printk(BIOS_ERR, "Vermeer extras: brand: SMU name has non-ASCII byte %02x at %u; "
			       "not written\n", (uint8_t)name[i], i);
			return;
		}
	for (unsigned int i = 0; i < BRAND_MSRS; i++)
		brand[i] = words[2 * i] | (uint64_t)words[2 * i + 1] << 32;

	if (mp_run_on_all_cpus_synchronously(brand_write, NULL) != CB_SUCCESS)
		printk(BIOS_ERR, "Vermeer extras: brand: mp_run failed\n");

	char cpuid_name[49] = { 0 };
	for (unsigned int i = 0; i < 3; i++) {
		const struct cpuid_result r = cpuid(0x80000002 + i);
		memcpy(cpuid_name + 16 * i, &r.eax, 4);
		memcpy(cpuid_name + 16 * i + 4, &r.ebx, 4);
		memcpy(cpuid_name + 16 * i + 8, &r.ecx, 4);
		memcpy(cpuid_name + 16 * i + 12, &r.edx, 4);
	}
	printk(BIOS_INFO, "Vermeer extras: brand: SMU \"%s\" written on %u CPUs, read-back "
	       "mismatch mask %08x, CPUID now \"%s\" -> %s\n", name, brand_done, brand_bad_mask,
	       cpuid_name, !brand_bad_mask && !strcmp(name, cpuid_name) ? "OK" : "MISMATCH");
}

/* ---------------------------------------------------------------- CPPC */

static unsigned int lowest_enabled_pstate(void)
{
	unsigned int last = 0;
	for (unsigned int p = 0; p < PSTATE_MSR_COUNT; p++) {
		union pstate_msr m = { .raw = rdmsr(PSTATE_MSR(p)).raw };
		if (m.pstate_en)
			last = p;
	}
	return last;
}

enum cb_err get_ccx_cppc_nom_frequency(uint32_t *freq)
{
	union pstate_msr p0 = { .raw = rdmsr(PSTATE_MSR(0)).raw };
	if (!freq || !p0.pstate_en)
		return CB_ERR;
	*freq = get_pstate_core_freq(p0);
	return *freq ? CB_SUCCESS : CB_ERR;
}

enum cb_err get_ccx_cppc_min_frequency(uint32_t *freq)
{
	union pstate_msr pl = { .raw = rdmsr(PSTATE_MSR(lowest_enabled_pstate())).raw };
	if (!freq || !pl.pstate_en)
		return CB_ERR;
	*freq = get_pstate_core_freq(pl);
	return *freq ? CB_SUCCESS : CB_ERR;
}

static uint64_t cppc_cap1[MAX_CPUS], cppc_en[MAX_CPUS];
static uint32_t cppc_slots;

static void cppc_read(void *unused)
{
	const unsigned int slot = __atomic_fetch_add(&cppc_slots, 1, __ATOMIC_SEQ_CST);
	if (slot >= MAX_CPUS)
		return;
	cppc_cap1[slot] = rdmsr(MSR_CPPC_CAPABILITY_1).raw;
	cppc_en[slot] = rdmsr(MSR_CPPC_ENABLE).raw;
}

static void check_cppc(void)
{
	const struct cpuid_result r = cpuid(0x80000008);
	const bool cppc = r.ebx & BIT(27);
	uint32_t nom = 0, min = 0;

	printk(BIOS_INFO, "Vermeer extras: CPPC: CPUID 80000008 EBX %08x (CPPC %s), _CPC %s\n",
	       r.ebx, cppc ? "supported" : "NOT reported",
	       CONFIG(SOC_AMD_COMMON_BLOCK_ACPI_CPPC) ? "generated" : "not generated");
	if (!cppc)
		return;
	if (mp_run_on_all_cpus_synchronously(cppc_read, NULL) != CB_SUCCESS)
		printk(BIOS_ERR, "Vermeer extras: CPPC: mp_run failed\n");
	unsigned int differ = 0, zero = 0;
	for (unsigned int i = 0; i < cppc_slots && i < MAX_CPUS; i++) {
		differ += cppc_cap1[i] != cppc_cap1[0];
		zero += !cppc_cap1[i];
	}
	const uint64_t c = cppc_cap1[0];
	printk(BIOS_INFO, "Vermeer extras: CPPC: CAP1 %016llx (highest %llu nominal %llu "
	       "lowest-nonlinear %llu lowest %llu) on %u CPUs, %u differ from CPU0, %u zero, "
	       "CPPC_ENABLE %llx\n", (unsigned long long)c, (unsigned long long)(c >> 24 & 0xff),
	       (unsigned long long)(c >> 16 & 0xff), (unsigned long long)(c >> 8 & 0xff),
	       (unsigned long long)(c & 0xff), cppc_slots, differ, zero,
	       (unsigned long long)cppc_en[0]);
	printk(BIOS_INFO, "Vermeer extras: CPPC: nominal %s %u MHz, lowest %s %u MHz (P%u)\n",
	       get_ccx_cppc_nom_frequency(&nom) == CB_SUCCESS ? "ok" : "FAILED", nom,
	       get_ccx_cppc_min_frequency(&min) == CB_SUCCESS ? "ok" : "FAILED", min,
	       lowest_enabled_pstate());
	/* Highest perf is per core on Zen 3 (preferred cores); different values are
	   expected there, but zero means _CPC points at an unimplemented register. */
	if (zero)
		printk(BIOS_ERR, "Vermeer extras: CPPC: %u CPUs report CAP1 = 0, "
		       "amd_pstate will not work on them\n", zero);
}

/* ---------------------------------------------------------------- IOMMU */

static void report_iommu(void *unused)
{
	const pci_devfn_t d = PCI_DEV(0, 0, 2);
	const uint32_t id = pci_s_read_config32(d, 0);

	if (id == 0xffffffff) {
		printk(BIOS_ERR, "Vermeer extras: IOMMU: 00:00.2 not present\n");
		return;
	}
	const uint32_t cap = pci_s_read_config32(d, 0x40);
	const uint32_t lo = pci_s_read_config32(d, 0x44), hi = pci_s_read_config32(d, 0x48);
	const uint32_t cmd = pci_s_read_config16(d, 0x04);
	printk(BIOS_INFO, "Vermeer extras: IOMMU: 00:00.2 id %08x cmd %04x cap %08x base %08x%08x "
	       "(enable %u) -> %s\n", id, cmd, cap, hi, lo, lo & 1,
	       (lo & 1) ? "enabled; Linux should log AMD-Vi" : "NOT enabled (devicetree off?)");
}

static void cpu_extras(void *unused)
{
	if (CONFIG(VERMEER_CPU_BRAND))
		set_brand_string();
	check_cppc();
}

BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_EXIT, cpu_extras, NULL);
BOOT_STATE_INIT_ENTRY(BS_WRITE_TABLES, BS_ON_ENTRY, report_iommu, NULL);
