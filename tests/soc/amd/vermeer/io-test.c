/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/data_fabric.h>
#include <amdblocks/ioapic.h>
#include <amdblocks/root_complex.h>
#include <device/pci.h>
#include <soc/pci_windows.h>
#include <string.h>
#include <tests/test.h>

DEVTREE_CONST struct device dev_root;
static struct bus bus;
static struct device df = { .upstream = &bus, .path.pci.devfn = PCI_DEVFN(DF_DEV, 0) };
static uint32_t df_regs[0x280 / sizeof(uint32_t)];

struct device *pcidev_on_root(uint8_t dev, uint8_t fn)
{
	assert_int_equal(dev, DF_DEV);
	assert_int_equal(fn, 0);
	return &df;
}

void __noreturn pcidev_die(void)
{
	fail_msg("Data Fabric device missing");
	__builtin_unreachable();
}

uint32_t pci_s_read_config32(pci_devfn_t dev, uint16_t reg)
{
	assert_int_equal(dev, PCI_DEV(0, DF_DEV, 0));
	assert_true(IS_ALIGNED(reg, sizeof(uint32_t)));
	assert_in_range(reg, DF_PCI_CFG_MAP(0), DF_MMIO_CONTROL(DF_MMIO_REG_SET_COUNT - 1));
	return df_regs[reg / sizeof(uint32_t)];
}

static void test_bus_zero_route(void **state)
{
	struct device domain = { .upstream = &bus, .path.type = DEVICE_PATH_DOMAIN };
	uint8_t segment, first, last;
	size_t count;

	/* Ignore a disabled map, a read-only map and a route starting at bus 1. */
	df_regs[DF_PCI_CFG_MAP(1) / 4] = 0x3f000011;
	df_regs[DF_PCI_CFG_MAP(2) / 4] = 0x3f010123;
	get_iohc_info(&count);
	assert_int_equal(count, 0);

	/* The ABL selected fabric ID 0x2a for buses 0 through 63. */
	df_regs[DF_PCI_CFG_MAP(3) / 4] = 0x3f0002a3;
	assert_int_equal(get_iohc_info(&count)->fabric_id, 0x2a);
	assert_int_equal(count, 1);
	assert_int_equal(get_iohc_fabric_id(&domain), 0x2a);
	assert_int_equal(get_iohc_misc_smn_base(&domain), 0x13e10000);
	assert_int_equal(data_fabric_get_pci_bus_numbers(&domain, &segment, &first, &last),
			 CB_SUCCESS);
	assert_int_equal(segment, 0);
	assert_int_equal(first, 0);
	assert_int_equal(last, 63);
}

static void test_non_pci_mmio(void **state)
{
	size_t count;
	const struct non_pci_mmio_reg *regs = get_iohc_non_pci_mmio_regs(&count);

	for (size_t i = 0; i < count; i++) {
		if (regs[i].res_idx != IOMMU_IOAPIC_IDX)
			continue;
		assert_int_equal(regs[i].iohc_misc_offset, 0x2f0);
		assert_int_equal(regs[i].size, 4 * KiB);
		return;
	}
	fail_msg("Missing IOAPIC resource");
}

static unsigned int writes;
static bool drop_limit;

void pci_s_write_config32(pci_devfn_t dev, uint16_t reg, uint32_t value)
{
	assert_int_equal(dev, PCI_DEV(0, DF_DEV, 0));
	assert_true(IS_ALIGNED(reg, sizeof(uint32_t)));
	assert_in_range(reg, DF_IO_BASE(0), DF_MMIO_CONTROL(DF_MMIO_REG_SET_COUNT - 1));
	writes++;
	if (reg == DF_MMIO_LIMIT(1) && drop_limit)
		return;
	df_regs[reg / sizeof(uint32_t)] = value;
}

static int setup_windows(void **state)
{
	memset(df_regs, 0, sizeof(df_regs));
	writes = 0;
	drop_limit = false;
	return 0;
}

static void check_window(unsigned int slot, uint64_t base, uint64_t limit)
{
	resource_t actual_base, actual_limit;

	data_fabric_get_mmio_base_size(slot, &actual_base, &actual_limit);
	assert_int_equal(actual_base, base);
	assert_int_equal(actual_limit, limit);
	assert_int_equal(df_regs[DF_MMIO_CONTROL(slot) / 4], 0x2a3);
}

static void test_pci_windows(void **state)
{
	assert_int_equal(vermeer_init_pci_windows(0x2a, 0xc0000000, false), CB_SUCCESS);
	assert_int_equal(df_regs[DF_IO_BASE(0) / 4], 3);
	assert_int_equal(df_regs[DF_IO_LIMIT(0) / 4], 0xf02a);
	check_window(0, 0xc0000000, 0xefffffff);
	check_window(1, 0xf8000000, 0xfebfffff);
	check_window(2, 0xfed00000, 0xfed0ffff);
	assert_int_equal(df_regs[DF_MMIO_CONTROL(3) / 4], 0);

	writes = 0;
	assert_int_equal(vermeer_init_pci_windows(0x2a, 0xc0000000, false), CB_SUCCESS);
	assert_int_equal(writes, 0);
}

static void test_high_window(void **state)
{
	assert_int_equal(vermeer_init_pci_windows(0x2a, 0x80000000, true), CB_SUCCESS);
	check_window(0, 0x80000000, 0xefffffff);
	check_window(3, 0x10000000000ULL, 0x7fcffffffffULL);
}

static void test_conflicting_route(void **state)
{
	assert_int_equal(vermeer_init_pci_windows(0x2a, 0xc0000001, false), CB_ERR);
	df_regs[DF_MMIO_BASE(2) / 4] = 0xd000;
	df_regs[DF_MMIO_LIMIT(2) / 4] = 0xdfff;
	df_regs[DF_MMIO_CONTROL(2) / 4] = 0x103;
	assert_int_equal(vermeer_init_pci_windows(0x2a, 0xc0000000, false), CB_ERR);
	assert_int_equal(writes, 0);
}

static void test_readback_failure(void **state)
{
	drop_limit = true;
	assert_int_equal(vermeer_init_pci_windows(0x2a, 0xc0000000, false), CB_ERR);
	assert_int_equal(df_regs[DF_MMIO_CONTROL(0) / 4], 0);
	assert_int_equal(df_regs[DF_MMIO_CONTROL(1) / 4], 0);
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(test_bus_zero_route),
		cmocka_unit_test(test_non_pci_mmio),
		cmocka_unit_test_setup(test_pci_windows, setup_windows),
		cmocka_unit_test_setup(test_high_window, setup_windows),
		cmocka_unit_test_setup(test_conflicting_route, setup_windows),
		cmocka_unit_test_setup(test_readback_failure, setup_windows),
	};
	return cb_run_group_tests(tests, NULL, NULL);
}
