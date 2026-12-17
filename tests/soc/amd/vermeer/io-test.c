/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/data_fabric.h>
#include <amdblocks/ioapic.h>
#include <amdblocks/root_complex.h>
#include <device/pci.h>
#include <tests/test.h>

DEVTREE_CONST struct device dev_root;
static struct bus bus;
static struct device df = { .upstream = &bus, .path.pci.devfn = PCI_DEVFN(DF_DEV, 0) };
static uint32_t cfg_map[DF_PCI_CFG_MAP_COUNT];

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
	assert_in_range(reg, DF_PCI_CFG_MAP(0), DF_PCI_CFG_MAP(ARRAY_SIZE(cfg_map) - 1));
	return cfg_map[(reg - DF_PCI_CFG_MAP(0)) / sizeof(uint32_t)];
}

static void test_bus_zero_route(void **state)
{
	struct device domain = { .upstream = &bus, .path.type = DEVICE_PATH_DOMAIN };
	uint8_t segment, first, last;
	size_t count;

	/* Ignore a disabled map, a read-only map and a route starting at bus 1. */
	cfg_map[1] = 0x3f000011;
	cfg_map[2] = 0x3f010123;
	get_iohc_info(&count);
	assert_int_equal(count, 0);

	/* The ABL selected fabric ID 0x2a for buses 0 through 63. */
	cfg_map[3] = 0x3f0002a3;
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

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(test_bus_zero_route),
		cmocka_unit_test(test_non_pci_mmio),
	};
	return cb_run_group_tests(tests, NULL, NULL);
}
