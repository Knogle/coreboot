/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <soc/apob.h>
#include <tests/test.h>

/* One unrelated 16-byte entry precedes the fabric memory map. */
struct test_apob {
	struct apob_base_header header;
	uint8_t other[16];
	uint8_t map[0x40 + 2 * 24];
};

static struct test_apob data;
static struct memranges ranges;
static struct range_entry entries[5];

static void set_hole(unsigned int index, uint64_t base, uint64_t size)
{
	uint8_t *hole = data.map + 0x40 + index * 24;

	write_le64(hole, base);
	write_le64(hole + 8, size);
	write_le32(hole + 16, 2);
}

static int setup(void **state)
{
	memranges_init_empty(&ranges, entries, ARRAY_SIZE(entries));
	data = (struct test_apob) {
		.header = {
			.signature = APOB_SIGNATURE,
			.size = sizeof(data),
			.offset_of_first_entry = offsetof(struct test_apob, other),
		},
	};
	write_le32(data.other + 12, sizeof(data.other));
	write_le32(data.map, 9);
	write_le32(data.map + 4, 9);
	write_le32(data.map + 12, sizeof(data.map));
	write_le64(data.map + 0x30, 17ULL * GiB);
	write_le32(data.map + 0x38, 2);
	return 0;
}

static bool parse(void)
{
	return vermeer_get_dram_map(&ranges, &data.header, sizeof(data), 17ULL * GiB);
}

static void test_reserved_top(void **state)
{
	set_hole(0, 3ULL * GiB, GiB);
	set_hole(1, 17ULL * GiB - 13 * MiB, 13 * MiB);
	assert_true(parse());

	const struct range_entry *entry = ranges.entries;
	assert_non_null(entry);
	assert_int_equal(range_entry_base(entry), 4ULL * GiB);
	assert_int_equal(range_entry_tag(entry), 0);
	assert_int_equal(range_entry_end(entry), 17ULL * GiB - 13 * MiB);
	entry = entry->next;
	assert_non_null(entry);
	assert_int_equal(range_entry_tag(entry), IORESOURCE_RESERVE);
	assert_int_equal(range_entry_size(entry), 13 * MiB);
	assert_int_equal(range_entry_end(entry), 17ULL * GiB);
	assert_null(entry->next);
}

static void test_overlap_and_tom2(void **state)
{
	set_hole(0, 7ULL * GiB, 3ULL * GiB);
	set_hole(1, 5ULL * GiB, 3ULL * GiB);
	assert_true(vermeer_get_dram_map(&ranges, &data.header, sizeof(data), 9ULL * GiB));

	const struct range_entry *entry = ranges.entries;
	assert_non_null(entry);
	assert_int_equal(range_entry_end(entry), 5ULL * GiB);
	entry = entry->next;
	assert_non_null(entry);
	assert_int_equal(range_entry_tag(entry), IORESOURCE_RESERVE);
	assert_int_equal(range_entry_base(entry), 5ULL * GiB);
	assert_int_equal(range_entry_end(entry), 9ULL * GiB);
	assert_null(entry->next);
}

static void test_bad_entries(void **state)
{
	set_hole(1, UINT64_MAX - 1, 2);
	assert_false(parse());
	set_hole(1, 0, 0);
	write_le32(data.map + 0x38, 3);
	assert_false(parse());
	write_le32(data.map + 0x38, 0);
	write_le32(data.map + 12, 16);
	assert_false(parse());
	write_le32(data.map + 12, sizeof(data.map));
	write_le32(data.other + 12, 0);
	assert_false(parse());
	write_le32(data.other + 12, UINT32_MAX);
	assert_false(parse());
	assert_true(memranges_is_empty(&ranges));
}

static void test_bad_header(void **state)
{
	data.header.size++;
	assert_false(parse());
	data.header.size--;
	data.header.offset_of_first_entry = UINT32_MAX;
	assert_false(parse());
	data.header.offset_of_first_entry = offsetof(struct test_apob, other);
	data.header.signature = 0;
	assert_false(parse());
	assert_true(memranges_is_empty(&ranges));
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test_setup(test_reserved_top, setup),
		cmocka_unit_test_setup(test_overlap_and_tom2, setup),
		cmocka_unit_test_setup(test_bad_entries, setup),
		cmocka_unit_test_setup(test_bad_header, setup),
	};
	return cb_run_group_tests(tests, NULL, NULL);
}
