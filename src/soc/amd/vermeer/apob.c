/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/helpers.h>
#include <soc/apob.h>
#include <types.h>

#define APOB_FABRIC_GROUP	9
#define APOB_SYSTEM_MEMORY_MAP	9

struct apob_entry {
	uint32_t group;
	uint32_t type;
	uint32_t instance;
	uint32_t size;
} __packed;

struct memory_hole {
	uint64_t base;
	uint64_t size;
	uint32_t type;
	uint32_t reserved;
} __packed;

struct system_memory_map {
	struct apob_entry header;
	uint8_t reserved[0x20];
	uint64_t top;
	uint32_t count;
	uint32_t padding;
	struct memory_hole holes[];
} __packed;

static const struct system_memory_map *find_memory_map(const struct apob_base_header *apob,
						       size_t capacity)
{
	if (capacity < sizeof(*apob) || apob->signature != APOB_SIGNATURE ||
	    apob->size > capacity || apob->offset_of_first_entry < sizeof(*apob))
		return NULL;

	size_t offset = apob->offset_of_first_entry;
	while (offset < apob->size && apob->size - offset >= sizeof(struct apob_entry)) {
		const struct apob_entry *entry = (const void *)((const uint8_t *)apob + offset);

		if (entry->size < sizeof(*entry) || entry->size > apob->size - offset)
			return NULL;

		if (entry->group == APOB_FABRIC_GROUP && entry->type == APOB_SYSTEM_MEMORY_MAP)
			return (const struct system_memory_map *)entry;

		offset += entry->size;
	}

	return NULL;
}

/* The PSP and SMU can retain parts of DRAM below TOP_MEM2 after boot. */
bool vermeer_get_dram_map(struct memranges *ranges, const struct apob_base_header *apob,
			  size_t capacity, uint64_t tom2)
{
	const uint64_t start = 4ULL * GiB;
	const struct system_memory_map *map = find_memory_map(apob, capacity);

	if (!map || map->header.size < sizeof(*map) || map->count > VERMEER_MAX_HOLES ||
	    map->count > (map->header.size - sizeof(*map)) / sizeof(*map->holes))
		return false;

	const uint64_t top = MIN(tom2, map->top);
	if (top <= start || !IS_ALIGNED(top, 4 * KiB))
		return false;

	for (size_t i = 0; i < map->count; i++) {
		if (map->holes[i].size > UINT64_MAX - map->holes[i].base)
			return false;
	}

	/* Insert reservations last so overlapping or unordered holes remain reserved. */
	memranges_insert(ranges, start, top - start, 0);
	for (size_t i = 0; i < map->count; i++) {
		const struct memory_hole *hole = &map->holes[i];
		const uint64_t base = MAX(start, hole->base);
		const uint64_t end = MIN(top, hole->base + hole->size);

		if (base < end)
			memranges_insert(ranges, base, end - base, IORESOURCE_RESERVE);
	}

	return true;
}
