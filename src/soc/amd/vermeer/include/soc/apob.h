/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef AMD_VERMEER_APOB_H
#define AMD_VERMEER_APOB_H

#include <amdblocks/apob_cache.h>
#include <memrange.h>

/* The Vermeer system memory map has room for 18 descriptors. */
#define VERMEER_MAX_HOLES	18

bool vermeer_get_dram_map(struct memranges *ranges, const struct apob_base_header *apob,
			  size_t capacity, uint64_t tom2);

#endif /* AMD_VERMEER_APOB_H */
