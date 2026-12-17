/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * CPPC through a PCC mailbox, the way stock 1.J5 publishes it (VERMEER_CPPC_PCC).
 *
 * Stock (analysis/state-1.J5-2026-11-02-235310/acpi): PCCT with one generic
 * subspace, 64 KiB shared memory (0xbcb70000 there, e820 reserved, UC), doorbell
 * 0xfd010540 (64-bit, write 1, preserve upper half), latency 4000 us, 60000/min.
 * Every \_PR.C0nn has a revision 3 _CPC whose registers are PCC offsets
 * n*0x100 + {0,4,8,c,14,18,1c,40,44,48,50}, MPERF/APERF as FFH e7/e8 and the
 * integers lowest/nominal MHz. Processor n is APIC ID n.
 *
 * The 5950X does not report MSR CPPC (CPUID 80000008 EBX[27] = 0, CPPC MSRs
 * read 0), so the MSR _CPC made Linux amd_pstate fail with -ENODEV.
 *
 * SMU sequence from the ASRock Rack B565D4-V1L port (github.com/Knogle,
 * vermeer/cppc_pcc.c, GPL-2.0): 0x17 GetCppcInfo, 0x39/0x3a nominal/lowest MHz,
 * 0x16 registers the shared memory. The service needs SMU feature bit 22, which
 * the stock DXE replay already enables (0x03 017ce7ff).
 *
 * Every step logs "Vermeer PCC:"; no ACPI is published unless the SMU answered
 * a test read with sane capabilities for every CPU.
 */

#include <acpi/acpi.h>
#include <acpi/acpi_pcct.h>
#include <acpi/acpigen.h>
#include <amdblocks/cppc.h>
#include <bootstate.h>
#include <cbmem.h>
#include <console/console.h>
#include <cpu/x86/cache.h>
#include <delay.h>
#include <device/device.h>
#include <device/mmio.h>
#include <amdblocks/smu.h>
#include <soc/smu.h>
#include <string.h>
#include <timer.h>
#include <types.h>

#define PCC_CBMEM_ID		0x43505043	/* "CPPC" */
#define PCC_BYTES		0x10000
#define PCC_STRIDE		0x100
#define PCC_SIGNATURE		0x50434300	/* "PCC\0" | subspace 0 */
#define PCC_DOORBELL		0xfd010540
#define PCC_MAX_CPUS		64

#define SMC_MSG_SET_CPPC_TABLE	0x16
#define SMC_MSG_GET_CPPC_INFO	0x17
#define SMC_MSG_GET_CPPC_NOM	0x39
#define SMC_MSG_GET_CPPC_LOW	0x3a

/* Generic communications subspace (type 0), ACPI 6.x 14.1.3 */
struct pcct_generic {
	uint8_t type, length, reserved[6];
	uint64_t base, bytes;
	acpi_addr_t doorbell;
	uint64_t preserve, write;
	uint32_t latency_us, max_rate;
	uint16_t min_turnaround_us;
} __packed;
_Static_assert(sizeof(struct pcct_generic) == 62, "PCCT type 0 size");

static uint8_t *shared;
static bool ready;
static uint32_t nominal_mhz, lowest_mhz;
static unsigned int ncpus;
static uint8_t slot_of_uid[PCC_MAX_CPUS];

static int32_t smu(uint32_t msg, uint32_t a0, uint32_t a1, uint32_t *out)
{
	struct smu_payload p = { .msg = { a0, a1 } };
	const int32_t resp = send_smu_message_raw(msg, &p);
	printk(BIOS_INFO, "Vermeer PCC: SMU %02x(%08x %08x) -> resp %d args %08x %08x %08x\n",
	       msg, a0, a1, resp, p.msg[0], p.msg[1], p.msg[2]);
	if (out)
		*out = p.msg[0];
	return resp;
}

static void flush_shared(size_t bytes)
{
	for (size_t i = 0; i < bytes; i += 64)
		clflush(shared + i);
	asm volatile("mfence" ::: "memory");
}

static uint32_t rd32(size_t off)
{
	clflush(shared + off);
	asm volatile("mfence" ::: "memory");
	return *(volatile uint32_t *)(shared + off);
}

/* ACPI processor UID -> APIC ID, in the same order acpi_create_madt_lapics() uses. */
static unsigned int map_uids(void)
{
	unsigned int n = 0, start = 0;
	for (unsigned int t = 0; t <= 1; t++) {
		for (struct device *d = all_devices; d; d = d->next) {
			if (d->path.type != DEVICE_PATH_APIC || !d->enabled ||
			    d->path.apic.thread_id != t || n >= PCC_MAX_CPUS)
				continue;
			slot_of_uid[n++] = d->path.apic.apic_id;
		}
		for (unsigned int i = start; i < n; i++)
			for (unsigned int j = i + 1; j < n; j++)
				if (slot_of_uid[j] < slot_of_uid[i]) {
					const uint8_t x = slot_of_uid[i];
					slot_of_uid[i] = slot_of_uid[j];
					slot_of_uid[j] = x;
				}
		start = n;
	}
	return n;
}

static void cppc_pcc_init(void *unused)
{
	uint32_t info = 0;

	ncpus = map_uids();
	printk(BIOS_INFO, "Vermeer PCC: %u CPUs, UID->APIC %u->%u %u->%u %u->%u\n", ncpus,
	       0, slot_of_uid[0], 1, ncpus > 1 ? slot_of_uid[1] : 0,
	       ncpus / 2, ncpus > 1 ? slot_of_uid[ncpus / 2] : 0);
	if (!ncpus || 8 + ncpus * PCC_STRIDE > PCC_BYTES) {
		printk(BIOS_ERR, "Vermeer PCC: CPU count %u unusable, not published\n", ncpus);
		return;
	}
	if (smu(SMC_MSG_GET_CPPC_INFO, 0, 0, &info) != 1 || !(info & 3)) {
		printk(BIOS_ERR, "Vermeer PCC: GetCppcInfo %08x: service not running, not published\n",
		       info);
		return;
	}
	printk(BIOS_INFO, "Vermeer PCC: CPPC info %08x (revision %u, field bitmap %06x, "
	       "MPERF/APERF FFH %u)\n", info, info & 3, info >> 2, !!(info & BIT(16)));
	if (smu(SMC_MSG_GET_CPPC_NOM, 0, 0, &nominal_mhz) != 1 ||
	    smu(SMC_MSG_GET_CPPC_LOW, 0, 0, &lowest_mhz) != 1 ||
	    !lowest_mhz || lowest_mhz > nominal_mhz) {
		printk(BIOS_ERR, "Vermeer PCC: frequencies nominal %u lowest %u bad, not published\n",
		       nominal_mhz, lowest_mhz);
		return;
	}

	/* 64 KiB aligned, inside CBMEM (e820 reserved for the OS, like stock's). */
	if (cbmem_find(PCC_CBMEM_ID)) {
		printk(BIOS_ERR, "Vermeer PCC: CBMEM id already used, not published\n");
		return;
	}
	uint8_t *owner = cbmem_add(PCC_CBMEM_ID, 2 * PCC_BYTES);
	if (!owner) {
		printk(BIOS_ERR, "Vermeer PCC: CBMEM allocation failed, not published\n");
		return;
	}
	shared = (uint8_t *)ALIGN_UP((uintptr_t)owner, PCC_BYTES);
	memset(shared, 0, PCC_BYTES);
	*(volatile uint32_t *)shared = PCC_SIGNATURE;
	flush_shared(PCC_BYTES);

	if (smu(SMC_MSG_SET_CPPC_TABLE, (uintptr_t)shared, 0, NULL) != 1) {
		printk(BIOS_ERR, "Vermeer PCC: SMU rejected shared memory %p, not published\n",
		       shared);
		return;
	}
	const uint32_t sig = rd32(0), cmdsts = rd32(4);
	printk(BIOS_INFO, "Vermeer PCC: shared %p registered, header %08x %08x (expect %08x "
	       "00010000)\n", shared, sig, cmdsts, PCC_SIGNATURE);

	/* One read command (0) through the doorbell, as the OS will do. */
	*(volatile uint16_t *)(shared + 4) = 0;
	*(volatile uint16_t *)(shared + 6) = 0;
	flush_shared(64);
	write32((void *)(uintptr_t)PCC_DOORBELL, 1);
	struct stopwatch sw;
	stopwatch_init_msecs_expire(&sw, 400);
	uint16_t status;
	while (!((status = rd32(4) >> 16) & 1) && !stopwatch_expired(&sw))
		udelay(10);
	printk(BIOS_INFO, "Vermeer PCC: read command status %04x after %lld us\n", status,
	       stopwatch_duration_usecs(&sw));
	if (!(status & 1)) {
		printk(BIOS_ERR, "Vermeer PCC: SMU did not complete the read, not published\n");
		return;
	}

	unsigned int bad = 0;
	flush_shared(8 + PCC_MAX_CPUS * PCC_STRIDE);
	for (unsigned int s = 0; s < ncpus; s++) {
		const volatile uint32_t *p = (void *)(shared + 8 + s * PCC_STRIDE);
		const bool ok = p[3] && p[3] <= p[2] && p[2] <= p[1] && p[1] <= p[0];
		bad += !ok;
		printk(ok ? BIOS_DEBUG : BIOS_ERR, "Vermeer PCC: slot %2u highest %3u nominal %3u "
		       "nonlinear %3u lowest %3u desired %3u min %3u max %3u enable %u epp %u%s\n",
		       s, p[0], p[1], p[2], p[3], p[5], p[6], p[7], p[(0x44) / 4],
		       p[0x50 / 4], ok ? "" : " BAD");
	}
	if (bad) {
		printk(BIOS_ERR, "Vermeer PCC: %u of %u slots bad, not published\n", bad, ncpus);
		return;
	}
	ready = true;
	printk(BIOS_INFO, "Vermeer PCC: OK, publishing PCCT and %u PCC _CPC (nominal %u MHz, "
	       "lowest %u MHz)\n", ncpus, nominal_mhz, lowest_mhz);
}

/* After the stock SMU DXE replay (BS_POST_DEVICE entry) enabled the features. */
BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_EXIT, cppc_pcc_init, NULL);

uintptr_t acpi_soc_fill_pcct(struct acpi_pcct *pcct, uintptr_t current)
{
	if (!ready)
		return 0;
	struct pcct_generic *s = (void *)current;
	memset(s, 0, sizeof(*s));
	s->type = 0;
	s->length = sizeof(*s);
	s->base = (uintptr_t)shared;
	s->bytes = PCC_BYTES;
	s->doorbell = (acpi_addr_t){ .space_id = ACPI_ADDRESS_SPACE_MEMORY, .bit_width = 64,
				     .access_size = ACPI_ACCESS_SIZE_QWORD_ACCESS,
				     .addrl = PCC_DOORBELL };
	s->preserve = 0xffffffff00000000ULL;
	s->write = 1;
	s->latency_us = 4000;
	s->max_rate = 60000;
	printk(BIOS_INFO, "Vermeer PCC: PCCT subspace 0 base %p\n", shared);
	return current + sizeof(*s);
}

static acpi_addr_t pcc(unsigned int slot, unsigned int off)
{
	return (acpi_addr_t){ .space_id = 0x0a, .bit_width = 32, .access_size = 0,
			      .addrl = slot * PCC_STRIDE + off };
}

/* Called inside each \_SB.Cxxx processor device by generate_cpu_entries(). */
void soc_generate_cpc(unsigned int uid)
{
	if (!ready || uid >= ncpus)
		return;
	const unsigned int s = slot_of_uid[uid];
	const acpi_addr_t none = ACPI_REG_UNSUPPORTED;
	const acpi_addr_t mperf = ACPI_REG_MSR(0xe7, 0, 64), aperf = ACPI_REG_MSR(0xe8, 0, 64);
	const acpi_addr_t regs[] = {
		pcc(s, 0x00), pcc(s, 0x04), pcc(s, 0x08), pcc(s, 0x0c), none,
		pcc(s, 0x14), pcc(s, 0x18), pcc(s, 0x1c), none, none, none,
		mperf, aperf, pcc(s, 0x40), pcc(s, 0x44), pcc(s, 0x48), none,
		pcc(s, 0x50), none,
	};
	acpigen_write_name("_CPC");
	acpigen_write_package(23);
	acpigen_write_dword(23);
	acpigen_write_byte(3);
	for (size_t i = 0; i < ARRAY_SIZE(regs); i++)
		acpigen_write_register_resource(&regs[i]);
	acpigen_write_dword(lowest_mhz);
	acpigen_write_dword(nominal_mhz);
	acpigen_pop_len();
}
