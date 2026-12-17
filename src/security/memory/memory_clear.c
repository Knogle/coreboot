/* SPDX-License-Identifier: GPL-2.0-only */

#if ENV_X86
#include <cpu/x86/pae.h>
#else
#define memset_pae(a, b, c, d, e) 0
#define PAE_PGTL_ALIGN 0
#define PAE_PGTL_SIZE 0
#define PAE_VMEM_ALIGN 0
#define PAE_VMEM_SIZE 0
#endif

#include <memrange.h>
#include <bootmem.h>
#include <bootstate.h>
#include <symbols.h>
#include <console/console.h>
#include <arch/memory_clear.h>
#include <string.h>
#include <security/memory/memory.h>
#include <cbmem.h>
#include <acpi/acpi.h>
#include <drivers/efi/capsules.h>

/* Helper to find free space for memset_pae. */
static uintptr_t get_free_memory_range(struct memranges *mem,
				       const resource_t align,
				       const resource_t size)
{
	const struct range_entry *r;

	/* Find a spot for virtual memory address */
	memranges_each_entry(r, mem) {
		if (range_entry_tag(r) != BM_MEM_RAM)
			continue;

		if (ALIGN_UP(range_entry_base(r) + size, align) + size >
		    range_entry_end(r))
			continue;

		return ALIGN_UP(range_entry_base(r) + size, align);
	}
	printk(BIOS_ERR, "%s: Couldn't find free memory range\n", __func__);

	return 0;
}

#if CONFIG(SECURITY_CLEAR_DRAM_PARALLEL)
#include <arch/cpu.h>
#include <cpu/x86/mp.h>
#include <timer.h>

#define CLEAR_CHUNK		(2 * MiB)
#define CLEAR_MAX_RANGES	32
#define CLEAR_TIMEOUT_MS	60000

/*
 * Work shared by all CPUs. Chunk k of the whole job lies in range r when
 * first_chunk[r] <= k < first_chunk[r + 1]; each chunk is one 2 MiB aligned
 * window clipped to its range, so it maps with a single PAE 2 MiB page.
 */
static struct {
	uint64_t base[CLEAR_MAX_RANGES];
	uint64_t end[CLEAR_MAX_RANGES];
	uint32_t first_chunk[CLEAR_MAX_RANGES + 1];
	unsigned int nranges;
	uintptr_t pgtbl;	/* CONFIG_MAX_CPUS page tables, PAE_PGTL_SIZE each */
	uintptr_t vmem;		/* 2 MiB virtual window, mapped per CPU */
	uint32_t next;		/* next chunk to hand out */
	uint32_t active;	/* CPUs inside clear_worker() */
	uint32_t failed;	/* a CPU could not clear a chunk it took */
	uint32_t done[CONFIG_MAX_CPUS];	/* chunks cleared per CPU, for the log */
} pclr;

static void clear_worker(void *unused)
{
	const unsigned long cpu = cpu_index();
	void *const pgtbl = (void *)(pclr.pgtbl + cpu * PAE_PGTL_SIZE);
	const uint32_t total = pclr.first_chunk[pclr.nranges];
	unsigned int r = 0;
	bool pae = false;

	if (cpu >= CONFIG_MAX_CPUS)
		return;

	/* Count in before taking chunks, so the BSP waits for every chunk handed out. */
	__atomic_fetch_add(&pclr.active, 1, __ATOMIC_SEQ_CST);

	for (;;) {
		const uint32_t k = __atomic_fetch_add(&pclr.next, 1, __ATOMIC_SEQ_CST);
		if (k >= total)
			break;

		/* k only grows on this CPU, and ranges are sorted, so r only moves forward. */
		while (k >= pclr.first_chunk[r + 1])
			r++;

		const uint64_t win = ALIGN_DOWN(pclr.base[r], CLEAR_CHUNK) +
				     (uint64_t)(k - pclr.first_chunk[r]) * CLEAR_CHUNK;
		const uint64_t start = MAX(win, pclr.base[r]);
		pclr.done[cpu]++;
		const uint64_t end = MIN(win + CLEAR_CHUNK, pclr.end[r]);

		if (end <= 4ULL * GiB) {
			/*
			 * Chunks are handed out in address order, so this CPU has not
			 * enabled paging yet and low memory is reached directly.
			 */
			if (pae) {
				__atomic_store_n(&pclr.failed, 1, __ATOMIC_SEQ_CST);
				continue;
			}
			memset((void *)(uintptr_t)start, 0, end - start);
			continue;
		}

		if (!pae) {
			if (init_pae_pagetables(pgtbl)) {
				__atomic_store_n(&pclr.failed, 1, __ATOMIC_SEQ_CST);
				break;
			}
			pae = true;
		}
		pae_map_2M_page(pgtbl, win, (void *)pclr.vmem);
		memset((void *)(pclr.vmem + (uintptr_t)(start - win)), 0, end - start);
	}

	if (pae)
		paging_disable_pae();

	__atomic_fetch_sub(&pclr.active, 1, __ATOMIC_SEQ_CST);
}

/*
 * Clear every BM_MEM_RAM range in mem on all CPUs. Returns true when all of it
 * was cleared; false means the caller must clear it with the sequential path.
 * The page tables are marked BM_MEM_TABLE in mem and cleared here at the end.
 */
static bool clear_memory_parallel(struct memranges *mem)
{
	const struct range_entry *r;
	struct stopwatch sw;
	uint32_t chunks = 0;
	unsigned int n = 0;
	const size_t pgtbl_size = CONFIG_MAX_CPUS * PAE_PGTL_SIZE;

	memset(&pclr, 0, sizeof(pclr));

	pclr.pgtbl = get_free_memory_range(mem, PAE_PGTL_ALIGN, pgtbl_size);
	if (!pclr.pgtbl)
		return false;
	memranges_insert(mem, pclr.pgtbl, pgtbl_size, BM_MEM_TABLE);

	pclr.vmem = get_free_memory_range(mem, PAE_VMEM_ALIGN, PAE_VMEM_SIZE);
	if (!pclr.vmem)
		return false;

	memranges_each_entry(r, mem) {
		if (range_entry_tag(r) != BM_MEM_RAM)
			continue;
		if (n == CLEAR_MAX_RANGES) {
			printk(BIOS_WARNING, "%s: more than %d ranges\n", __func__,
			       CLEAR_MAX_RANGES);
			return false;
		}
		pclr.base[n] = range_entry_base(r);
		pclr.end[n] = range_entry_end(r);
		pclr.first_chunk[n] = chunks;
		chunks += (ALIGN_UP(pclr.end[n], CLEAR_CHUNK) -
			   ALIGN_DOWN(pclr.base[n], CLEAR_CHUNK)) / CLEAR_CHUNK;
		printk(BIOS_DEBUG, "%s: Clearing DRAM %016llx-%016llx\n", __func__,
		       pclr.base[n], pclr.end[n]);
		n++;
	}
	pclr.first_chunk[n] = chunks;
	pclr.nranges = n;

	stopwatch_init_msecs_expire(&sw, CLEAR_TIMEOUT_MS);

	/* Returns once the APs took the job; the BSP then works alongside them. */
	if (mp_run_on_aps(clear_worker, NULL, MP_RUN_ON_ALL_CPUS,
			  100 * USECS_PER_MSEC) != CB_SUCCESS)
		printk(BIOS_WARNING, "%s: not all APs started; continuing\n", __func__);

	clear_worker(NULL);

	while (__atomic_load_n(&pclr.active, __ATOMIC_SEQ_CST)) {
		if (stopwatch_expired(&sw)) {
			printk(BIOS_ERR, "%s: APs did not finish\n", __func__);
			return false;
		}
		asm volatile ("pause");
	}

	memset((void *)pclr.pgtbl, 0, pgtbl_size);

	if (__atomic_load_n(&pclr.failed, __ATOMIC_SEQ_CST)) {
		printk(BIOS_ERR, "%s: a CPU could not clear its chunk\n", __func__);
		return false;
	}

	printk(BIOS_INFO, "%s: %u MiB in %u ranges cleared on all CPUs in %lld ms\n",
	       __func__, chunks * (unsigned int)(CLEAR_CHUNK / MiB), n,
	       stopwatch_duration_msecs(&sw));

	unsigned int cpus = 0, most = 0;
	for (unsigned int i = 0; i < CONFIG_MAX_CPUS; i++) {
		cpus += pclr.done[i] != 0;
		most = MAX(most, pclr.done[i]);
	}
	printk(BIOS_INFO, "%s: %u CPUs took chunks; BSP %u, most on one CPU %u\n",
	       __func__, cpus, pclr.done[0], most);
	return true;
}
#endif

/*
 * Clears all memory regions marked as BM_MEM_RAM.
 * Uses memset_pae if the memory region can't be accessed by memset and
 * architecture is x86.
 *
 * @return 0 on success, 1 on error
 */
static void clear_memory(void *unused)
{
	const struct range_entry *r;
	struct memranges mem;
	uintptr_t pgtbl, vmem_addr;

	if (acpi_is_wakeup_s3())
		return;

	/* Process capsules before clearing memory and only if not waking up from S3. */
	efi_parse_capsules();

	if (!security_clear_dram_request())
		return;

	/* FSP1.0 is marked as MMIO and won't appear here */

	memranges_init(&mem, IORESOURCE_MEM | IORESOURCE_FIXED |
			IORESOURCE_STORED | IORESOURCE_ASSIGNED |
			IORESOURCE_CACHEABLE,
			IORESOURCE_MEM | IORESOURCE_FIXED |
			IORESOURCE_STORED | IORESOURCE_ASSIGNED |
			IORESOURCE_CACHEABLE,
			BM_MEM_RAM);

	/* Add reserved entries */
	void *baseptr;
	size_t size;

	/* Only skip CBMEM, stage program, stack and heap are included there. */

	if (cbmem_get_region(&baseptr, &size))
		die("Could not find cbmem region");
	memranges_insert(&mem, (uintptr_t)baseptr, size, BM_MEM_TABLE);

#if CONFIG(SOC_AMD_COMMON_BLOCK_APOB)
	/*
	 * AMD: the APOB (memory training results and SPD copies, no secrets) is
	 * still read after this point by the APOB NV cache update and the SMBIOS
	 * DIMM inventory.
	 */
	memranges_insert(&mem, CONFIG_PSP_APOB_DRAM_ADDRESS, CONFIG_PSP_APOB_DRAM_SIZE,
			 BM_MEM_TABLE);
#endif

#if CONFIG(SECURITY_CLEAR_DRAM_PARALLEL)
	if (clear_memory_parallel(&mem)) {
		memranges_teardown(&mem);
		return;
	}
	printk(BIOS_WARNING, "%s: falling back to clearing on the BSP only\n", __func__);
	/* The parallel page tables stay BM_MEM_TABLE here; clear them at the end. */
#endif

	if (ENV_X86) {
		/* Find space for PAE enabled memset */
		pgtbl = get_free_memory_range(&mem, PAE_PGTL_ALIGN, PAE_PGTL_SIZE);

		/* Don't touch page tables while clearing */
		memranges_insert(&mem, pgtbl, PAE_PGTL_SIZE, BM_MEM_TABLE);

		vmem_addr = get_free_memory_range(&mem, PAE_VMEM_ALIGN, PAE_VMEM_SIZE);

		printk(BIOS_SPEW, "%s: pgtbl at %p, virt memory at %p\n",
		__func__, (void *)pgtbl, (void *)vmem_addr);
	}

	/* Now clear all usable DRAM */
	memranges_each_entry(r, &mem) {
		if (range_entry_tag(r) != BM_MEM_RAM)
			continue;
		printk(BIOS_DEBUG, "%s: Clearing DRAM %016llx-%016llx\n",
		       __func__, range_entry_base(r), range_entry_end(r));

		/* Does regular memset work? */
		if (sizeof(resource_t) == sizeof(void *) ||
		    !(range_entry_end(r) >> (sizeof(void *) * 8))) {
			/* fastpath */
			memset((void *)(uintptr_t)range_entry_base(r), 0,
			       range_entry_size(r));
		}
		/* Use PAE if available */
		else if (ENV_X86) {
			if (memset_pae(range_entry_base(r), 0,
			    range_entry_size(r), (void *)pgtbl,
			    (void *)vmem_addr))
				printk(BIOS_ERR, "%s: Failed to memset "
				       "memory\n", __func__);
		} else {
			printk(BIOS_ERR, "%s: Failed to memset memory\n",
			       __func__);
		}
	}

	if (ENV_X86) {
		/* Clear previously skipped memory reserved for pagetables */
		printk(BIOS_DEBUG, "%s: Clearing DRAM %016lx-%016lx\n",
		__func__, pgtbl, pgtbl + PAE_PGTL_SIZE);

		memset((void *)pgtbl, 0, PAE_PGTL_SIZE);
	}

#if CONFIG(SECURITY_CLEAR_DRAM_PARALLEL)
	/* Parallel attempt failed: clear its page-table block too, unless a CPU still uses it. */
	if (pclr.pgtbl && !__atomic_load_n(&pclr.active, __ATOMIC_SEQ_CST))
		memset((void *)pclr.pgtbl, 0, CONFIG_MAX_CPUS * PAE_PGTL_SIZE);
#endif

	memranges_teardown(&mem);
}

/* After DEV_INIT as MTRRs needs to be configured on x86 */
BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_EXIT, clear_memory, NULL);
