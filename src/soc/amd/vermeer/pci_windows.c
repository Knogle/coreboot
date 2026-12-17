/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/data_fabric.h>
#include <arch/hpet.h>
#include <arch/ioapic.h>
#include <soc/pci_windows.h>

/* The ABL can leave the PCI bus map enabled without any I/O or MMIO routes. */
static enum cb_err enable_io(unsigned int fabric_id)
{
	int slot = -1;

	for (unsigned int i = 0; i < DF_IO_REG_COUNT; i++) {
		const union df_io_base base = {
			.raw = data_fabric_broadcast_read32(DF_IO_BASE(i)),
		};

		if (!base.re && !base.we) {
			if (slot < 0)
				slot = i;
			continue;
		}

		/* Do not overlap an existing route in the 16-bit I/O space. */
		if (base.io_base > (UINT16_MAX >> DF_IO_ADDR_SHIFT))
			continue;

		const union df_io_limit limit = {
			.raw = data_fabric_broadcast_read32(DF_IO_LIMIT(i)),
		};
		if (base.re && base.we && limit.dst_fabric_id == fabric_id)
			return CB_SUCCESS;
		return CB_ERR;
	}

	if (slot < 0)
		return CB_ERR;

	const union df_io_base base = { .re = 1, .we = 1 };
	const union df_io_limit limit = {
		.dst_fabric_id = fabric_id,
		.io_limit = UINT16_MAX >> DF_IO_ADDR_SHIFT,
	};

	data_fabric_broadcast_write32(DF_IO_LIMIT(slot), limit.raw);
	if (data_fabric_broadcast_read32(DF_IO_LIMIT(slot)) != limit.raw)
		return CB_ERR;
	data_fabric_broadcast_write32(DF_IO_BASE(slot), base.raw);
	if (data_fabric_broadcast_read32(DF_IO_BASE(slot)) != base.raw)
		return CB_ERR;

	return CB_SUCCESS;
}

struct mmio_window {
	uint64_t base;
	uint64_t limit;
};

enum cb_err vermeer_init_pci_windows(unsigned int fabric_id, uint32_t tom, bool above_4g)
{
	/* Leave the interrupt ranges around the HPET out of PCI MMIO. */
	const struct mmio_window windows[] = {
		{ tom, 0xefffffff },
		{ CONFIG_ECAM_MMCONF_BASE_ADDRESS, IO_APIC_ADDR - 1 },
		{ HPET_BASE_ADDRESS, HPET_BASE_ADDRESS + 64 * KiB - 1 },
		{ 1ULL << 40, (8ULL << 40) - DF_RESERVED_TOP_12GB_MMIO_SIZE - 1 },
	};
	const size_t count = ARRAY_SIZE(windows) - !above_4g;
	const union df_mmio_control ctrl = { .re = 1, .we = 1, .dst_fabric_id = fabric_id };
	unsigned int slots[ARRAY_SIZE(windows)];
	size_t available = 0;

	if (!tom || tom > windows[0].limit || !IS_ALIGNED(tom, 1 << DF_MMIO_SHIFT))
		return CB_ERR;

	for (unsigned int i = 0; i < DF_MMIO_REG_SET_COUNT; i++) {
		const union df_mmio_control route = {
			.raw = data_fabric_broadcast_read32(DF_MMIO_CONTROL(i)),
		};
		if (!route.re && !route.we) {
			if (available < count)
				slots[available++] = i;
			continue;
		}

		/* Keep the mappings on a warm boot. Never replace a live window. */
		if (route.re && route.we && !route.np && route.dst_fabric_id == fabric_id)
			return enable_io(fabric_id);

		resource_t base, limit;
		data_fabric_get_mmio_base_size(i, &base, &limit);
		for (size_t j = 0; j < count; j++) {
			if (base <= windows[j].limit && limit >= windows[j].base)
				return CB_ERR;
		}
	}

	if (available < count || enable_io(fabric_id) != CB_SUCCESS)
		return CB_ERR;

	for (size_t i = 0; i < count; i++) {
		const unsigned int slot = slots[i];
		const uint32_t base = windows[i].base >> DF_MMIO_SHIFT;
		const uint32_t limit = windows[i].limit >> DF_MMIO_SHIFT;

		/* Verify every window before enabling any of them. */
		data_fabric_broadcast_write32(DF_MMIO_BASE(slot), base);
		data_fabric_broadcast_write32(DF_MMIO_LIMIT(slot), limit);
		if (data_fabric_broadcast_read32(DF_MMIO_BASE(slot)) != base ||
		    data_fabric_broadcast_read32(DF_MMIO_LIMIT(slot)) != limit)
			return CB_ERR;
	}

	for (size_t i = 0; i < count; i++) {
		const unsigned int slot = slots[i];

		data_fabric_broadcast_write32(DF_MMIO_CONTROL(slot), ctrl.raw);
		if (data_fabric_broadcast_read32(DF_MMIO_CONTROL(slot)) != ctrl.raw)
			return CB_ERR;
	}

	return CB_SUCCESS;
}
