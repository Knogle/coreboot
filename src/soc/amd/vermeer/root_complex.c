/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/data_fabric.h>
#include <amdblocks/root_complex.h>
#include <types.h>

/* Vermeer exposes one PCI domain through root bridge 3 of the I/O die. */
const struct domain_iohc_info *get_iohc_info(size_t *count)
{
	static struct domain_iohc_info iohc;

	/* The ABL routes bus 0 to the active IOHC before releasing the CPU. */
	for (unsigned int i = 0; !iohc.misc_smn_base && i < DF_PCI_CFG_MAP_COUNT; i++) {
		const union df_pci_cfg_map map = {
			.raw = data_fabric_broadcast_read32(DF_PCI_CFG_MAP(i)),
		};

		if (!map.re || !map.we || map.bus_num_base != 0)
			continue;

		iohc.fabric_id = map.dst_fabric_id;
		iohc.misc_smn_base = SMN_IOHC_MISC_BASE_13E1;
	}

	*count = iohc.misc_smn_base ? 1 : 0;
	return &iohc;
}
