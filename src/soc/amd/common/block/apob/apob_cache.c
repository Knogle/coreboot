/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <acpi/acpi.h>
#include <amdblocks/apob_cache.h>
#include <assert.h>
#include <boot_device.h>
#include <bootstate.h>
#include <commonlib/helpers.h>
#include <commonlib/region.h>
#include <commonlib/bsd/xxhash.h>
#include <console/console.h>
#include <fmap.h>
#include <fmap_config.h>
#include <security/vboot/vboot_common.h>
#include <spi_flash.h>
#include <string.h>
#include <thread.h>
#include <timestamp.h>
#include <types.h>
#include <pc80/mc146818rtc.h>

#define DEFAULT_MRC_CACHE	"RW_MRC_CACHE"
#define DEFAULT_MRC_CACHE_SIZE	FMAP_SECTION_RW_MRC_CACHE_SIZE

#if CONFIG(HAS_RECOVERY_MRC_CACHE)
#define RECOVERY_MRC_CACHE	"RECOVERY_MRC_CACHE"
#define RECOVERY_MRC_CACHE_SIZE	FMAP_SECTION_RECOVERY_MRC_CACHE_SIZE
#else
#define RECOVERY_MRC_CACHE	DEFAULT_MRC_CACHE
#define RECOVERY_MRC_CACHE_SIZE	DEFAULT_MRC_CACHE_SIZE
#endif

#if CONFIG(SOC_AMD_COMMON_BLOCK_APOB_HASH)
#define MRC_HASH_SIZE		((uint32_t)sizeof(uint64_t))
#else
#define MRC_HASH_SIZE		0
#endif
#define MRC_HASH_OFFSET		(DEFAULT_MRC_CACHE_SIZE-MRC_HASH_SIZE)
#define MRC_HASH_UNINITIALIZED	0xffffffffull

#if !CONFIG_PSP_APOB_DRAM_ADDRESS
#error Incorrect APOB configuration setting(s)
#endif

static_assert(CONFIG_PSP_APOB_DRAM_SIZE == DEFAULT_MRC_CACHE_SIZE,
	"APOB DRAM reserved space != to MRC CACHE size - check your config");

static_assert(CONFIG_PSP_APOB_DRAM_SIZE == RECOVERY_MRC_CACHE_SIZE,
	"APOB DRAM reserved space != to RECOVERY MRC CACHE size - check your config");

static bool apob_header_valid(const struct apob_base_header *apob_header_ptr, const char *where)
{
	uint32_t size_plus_hash = apob_header_ptr->size + MRC_HASH_SIZE;

	if (apob_header_ptr->signature != APOB_SIGNATURE) {
		printk(BIOS_WARNING, "Invalid %s APOB signature %x\n",
			where, apob_header_ptr->signature);
		return false;
	}

	if (apob_header_ptr->size == 0 || size_plus_hash > DEFAULT_MRC_CACHE_SIZE) {
		printk(BIOS_WARNING, "%s APOB data is too large (%x + %x) > %x\n",
			where, apob_header_ptr->size, MRC_HASH_SIZE, DEFAULT_MRC_CACHE_SIZE);
		return false;
	}

	return true;
}

static void *get_apob_dram_address(void)
{
	/*
	 * TODO: Find the APOB destination by parsing the PSP's tables
	 * (once vboot is implemented).
	 */
	void *apob_src_ram = (void *)(uintptr_t)CONFIG_PSP_APOB_DRAM_ADDRESS;

	if (apob_header_valid(apob_src_ram, "RAM") == false)
		return NULL;

	return apob_src_ram;
}

static enum cb_err get_nv_rdev(struct region_device *r)
{
	if  (fmap_locate_area_as_rdev(vboot_recovery_mode_enabled() ?
				      RECOVERY_MRC_CACHE : DEFAULT_MRC_CACHE, r) < 0) {
		printk(BIOS_ERR, "No APOB NV region is found in flash\n");
		return CB_ERR;
	}

	return CB_SUCCESS;
}

static enum cb_err get_nv_rdev_rw(struct region_device *r)
{
	if  (fmap_locate_area_as_rdev_rw(vboot_recovery_mode_enabled() ?
					 RECOVERY_MRC_CACHE : DEFAULT_MRC_CACHE, r) < 0) {
		printk(BIOS_ERR, "No APOB NV region is found in flash\n");
		return CB_ERR;
	}

	return CB_SUCCESS;
}

static struct apob_thread_context {
	uint8_t buffer[DEFAULT_MRC_CACHE_SIZE] __aligned(64);
	struct thread_handle handle;
	struct region_device apob_rdev;
} global_apob_thread;

static enum cb_err apob_thread_entry(void *arg)
{
	ssize_t size;
	struct apob_thread_context *thread = arg;

	printk(BIOS_DEBUG, "APOB thread running\n");
	size = rdev_readat(&thread->apob_rdev, thread->buffer, 0,
		    region_device_sz(&thread->apob_rdev));

	printk(BIOS_DEBUG, "APOB thread done\n");

	if (size == region_device_sz(&thread->apob_rdev))
		return CB_SUCCESS;

	return CB_ERR;
}

void start_apob_cache_read(void)
{
	struct apob_thread_context *thread = &global_apob_thread;

	if (!CONFIG(COOP_MULTITASKING) || CONFIG(SOC_AMD_COMMON_BLOCK_APOB_HASH))
		return;

	/* We don't perform any comparison on S3 resume */
	if (acpi_is_wakeup_s3())
		return;

	if (get_nv_rdev(&thread->apob_rdev) != CB_SUCCESS)
		return;

	assert(ARRAY_SIZE(thread->buffer) == region_device_sz(&thread->apob_rdev));

	printk(BIOS_DEBUG, "Starting APOB preload\n");
	if (thread_run(&thread->handle, apob_thread_entry, thread))
		printk(BIOS_ERR, "Failed to start APOB preload thread\n");
}

static void *get_apob_from_nv_rdev(struct region_device *read_rdev)
{
	struct apob_base_header apob_header;

	if (rdev_readat(read_rdev, &apob_header, 0, sizeof(apob_header)) < 0) {
		printk(BIOS_ERR, "Couldn't read APOB header!\n");
		return NULL;
	}

	if (apob_header_valid(&apob_header, "ROM") == false) {
		printk(BIOS_ERR, "No APOB NV data!\n");
		return NULL;
	}

	assert(CONFIG(BOOT_DEVICE_MEMORY_MAPPED));
	return rdev_mmap_full(read_rdev);
}

static uint64_t get_apob_hash_from_nv_rdev(const struct region_device *read_rdev)
{
	uint64_t hash;

	if (rdev_readat(read_rdev, &hash, MRC_HASH_OFFSET, MRC_HASH_SIZE) < 0) {
		printk(BIOS_ERR, "Couldn't read APOB hash!\n");
		return MRC_HASH_UNINITIALIZED;
	}

	return hash;
}

static void update_apob_nv_hash(uint64_t hash, struct region_device *write_rdev)
{
	if (rdev_writeat(write_rdev, &hash, MRC_HASH_OFFSET, MRC_HASH_SIZE) < 0) {
		printk(BIOS_ERR, "APOB hash flash region update failed\n");
	}
}

/* Lets a mainboard keep the flash copy untouched, e.g. behind a setup option. */
__weak bool apob_nv_update_allowed(void)
{
	return true;
}

/* Save APOB buffer to flash */
/* Log which APOB entries changed since the copy in flash (16-byte group/type/instance/size headers). */
static void log_apob_diff(const struct apob_base_header *ram, const struct apob_base_header *rom)
{
	const uint8_t *a = (const uint8_t *)ram, *b = (const uint8_t *)rom;
	uint32_t off = ram->offset_of_first_entry;
	unsigned int shown = 0;

	if (rom->size != ram->size || rom->offset_of_first_entry != off) {
		printk(BIOS_INFO, "APOB diff: size %x/%x first entry %x/%x (RAM/flash)\n",
		       ram->size, rom->size, off, rom->offset_of_first_entry);
		return;
	}
	if (off >= sizeof(*ram) && memcmp(a, b, off))
		printk(BIOS_INFO, "APOB diff: base header (%x bytes)\n", off);

	while (off <= ram->size - 16 && shown < 24) {
		const uint32_t *e = (const uint32_t *)(a + off);
		const uint32_t len = e[3];
		uint32_t first = 0, count = 0;

		if (len < 16 || len > ram->size - off) {
			printk(BIOS_INFO, "APOB diff: stop at +%x (entry size %x)\n", off, len);
			return;
		}
		for (uint32_t i = 0; i < len; i++) {
			if (a[off + i] != b[off + i]) {
				if (!count)
					first = i;
				count++;
			}
		}
		if (count) {
			printk(BIOS_INFO, "APOB diff: entry +%05x group %x type %x inst %x size %x: "
			       "%u bytes differ, first at +%x\n", off, e[0], e[1], e[2], len,
			       count, first);
			shown++;
		}
		off += len;
	}
}

#define APOB_NV_SECTOR	(4 * KiB)

/*
 * Rewrite only the flash sectors whose contents changed. Erasing the whole
 * region takes about a second, and ABL changes only a few entries from one
 * boot to the next. rom must be the current flash copy, of the same size.
 * Returns the number of sectors rewritten, or -1 on a flash error.
 */
static int update_apob_changed_sectors(struct region_device *write_rdev,
				       const struct apob_base_header *ram,
				       const struct apob_base_header *rom)
{
	const uint8_t *const src = (const uint8_t *)ram;
	const uint8_t *const old = (const uint8_t *)rom;
	const size_t size = ram->size;
	int n = 0;

	for (size_t off = 0; off < size; off += APOB_NV_SECTOR) {
		const size_t len = MIN(APOB_NV_SECTOR, size - off);

		/* Compared before this sector is touched; later sectors are untouched. */
		if (!memcmp(src + off, old + off, len))
			continue;
		if (rdev_eraseat(write_rdev, off, APOB_NV_SECTOR) < 0 ||
		    rdev_writeat(write_rdev, src + off, off, len) < 0)
			return -1;
		n++;
	}
	return n;
}

static void soc_update_apob_cache(void *unused)
{
	struct apob_base_header *apob_rom = NULL;
	struct region_device read_rdev, write_rdev;
	bool update_needed = false;
	const struct apob_base_header *apob_src_ram;
	uint64_t ram_hash, nv_hash;

	/* Nothing to update in case of S3 resume. */
	if (acpi_is_wakeup_s3() || !apob_nv_update_allowed())
		return;

	apob_src_ram = get_apob_dram_address();
	if (apob_src_ram == NULL)
		return;

	if (get_nv_rdev(&read_rdev) != CB_SUCCESS)
		return;

	timestamp_add_now(TS_AMD_APOB_READ_START);

	if (CONFIG(SOC_AMD_COMMON_BLOCK_APOB_HASH)) {
		nv_hash = get_apob_hash_from_nv_rdev(&read_rdev);
		ram_hash = xxh64(apob_src_ram, apob_src_ram->size, 0);

		if (nv_hash != ram_hash) {
			printk(BIOS_INFO, "APOB RAM hash differs from flash\n");
			update_needed = true;
		} else {
			printk(BIOS_DEBUG, "APOB hash matches flash\n");
			timestamp_add_now(TS_AMD_APOB_END);
			return;
		}
	}

	if (CONFIG(COOP_MULTITASKING) && thread_join(&global_apob_thread.handle) == CB_SUCCESS)
		apob_rom = (struct apob_base_header *)global_apob_thread.buffer;
	else if (!update_needed)
		apob_rom = get_apob_from_nv_rdev(&read_rdev);

	if (apob_rom == NULL) {
		update_needed = true;
	} else if (memcmp(apob_src_ram, apob_rom, apob_src_ram->size)) {
		printk(BIOS_INFO, "APOB RAM copy differs from flash\n");
		if (CONFIG(VERMEER_APOB_NV_CACHE))
			log_apob_diff(apob_src_ram, apob_rom);
		update_needed = true;
	} else
		printk(BIOS_DEBUG, "APOB valid copy is already in flash\n");

	if (!update_needed) {
		timestamp_add_now(TS_AMD_APOB_END);
		return;
	}

	printk(BIOS_SPEW, "Copy APOB from RAM %p/%#x to flash %#zx/%#zx\n",
		apob_src_ram, apob_src_ram->size,
		region_device_offset(&read_rdev), region_device_sz(&read_rdev));

	if (get_nv_rdev_rw(&write_rdev) != CB_SUCCESS)
		return;

	timestamp_add_now(TS_AMD_APOB_ERASE_START);

	if (CONFIG(VERMEER_APOB_NV_CACHE) && !CONFIG(SOC_AMD_COMMON_BLOCK_APOB_HASH) &&
	    apob_rom != NULL &&
	    apob_rom->size == apob_src_ram->size &&
	    apob_src_ram->size <= DEFAULT_MRC_CACHE_SIZE) {
		timestamp_add_now(TS_AMD_APOB_WRITE_START);
		const int n = update_apob_changed_sectors(&write_rdev, apob_src_ram, apob_rom);
		if (n < 0) {
			printk(BIOS_ERR, "APOB flash sector update failed\n");
			return;
		}
		cmos_write(0x5A, 0x86);
		cmos_write(0xA5, 0x87);
		timestamp_add_now(TS_AMD_APOB_END);
		printk(BIOS_INFO, "Updated APOB in flash: %d of %zu sectors rewritten\n",
		       n, DIV_ROUND_UP((size_t)apob_src_ram->size, APOB_NV_SECTOR));
		return;
	}

	/* write data to flash region */
	if (rdev_eraseat(&write_rdev, 0, DEFAULT_MRC_CACHE_SIZE) < 0) {
		printk(BIOS_ERR, "APOB flash region erase failed\n");
		return;
	}

	timestamp_add_now(TS_AMD_APOB_WRITE_START);

	if (rdev_writeat(&write_rdev, apob_src_ram, 0, apob_src_ram->size) < 0) {
		printk(BIOS_ERR, "APOB flash region update failed\n");
		return;
	}

	if (CONFIG(SOC_AMD_COMMON_BLOCK_APOB_HASH))
		update_apob_nv_hash(ram_hash, &write_rdev);

	// update the signature in CMOS to indicate APOB updated.
	cmos_write(0x5A, 0x86);
	cmos_write(0xA5, 0x87);

	timestamp_add_now(TS_AMD_APOB_END);

	printk(BIOS_INFO, "Updated APOB in flash\n");
}

static void *get_apob_nv_address(void)
{
	struct region_device rdev;

	if (get_nv_rdev(&rdev) != CB_SUCCESS)
		return NULL;

	return get_apob_from_nv_rdev(&rdev);
}

void *soc_fill_apob_cache(void)
{
	/* If this is non-S3 boot, then use the APOB data placed by PSP in DRAM. */
	if (!acpi_is_wakeup_s3())
		return get_apob_dram_address();

	/*
	 * In case of S3 resume, PSP does not copy APOB data to DRAM. Thus, coreboot needs to
	 * provide the APOB NV data from RW_MRC_CACHE on SPI flash so that FSP can use it
	 * without having to traverse the BIOS directory table.
	 */
	return get_apob_nv_address();
}

/*
 * BS_POST_DEVICE was chosen because this gives start_apob_cache_read plenty of time to read
 * the APOB from SPI.
 */
BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_EXIT, soc_update_apob_cache, NULL);
