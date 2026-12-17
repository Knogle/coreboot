/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/data_fabric.h>
#include <amdblocks/root_complex.h>
#include <console/console.h>
#include <cpu/amd/mtrr.h>
#include <device/device.h>
#include <device/pci.h>
#include <soc/pci_windows.h>
#include <static.h>
#include "chip.h"

static void vermeer_domain_read_resources(struct device *domain)
{
	const struct soc_amd_vermeer_config *config = config_of_soc();
	const int fabric_id = get_iohc_fabric_id(domain);

	if (fabric_id < 0 || vermeer_init_pci_windows(fabric_id, get_top_of_mem_below_4gb(),
						     config->above_4g_mmio) != CB_SUCCESS)
		printk(BIOS_ERR, "Failed to set up Vermeer PCI windows\n");

	amd_pci_domain_read_resources(domain);
}

struct device_operations vermeer_pci_domain_ops = {
	.read_resources	= vermeer_domain_read_resources,
	.set_resources	= pci_domain_set_resources,
	.scan_bus	= amd_pci_domain_scan_bus,
	.init		= amd_pci_domain_init,
};

/* The host bridge has no PCI BARs. */
struct device_operations vermeer_root_complex_operations = {
	.read_resources		= noop_read_resources,
	.set_resources		= noop_set_resources,
	.enable_resources	= pci_dev_enable_resources,
};

struct chip_operations soc_amd_vermeer_ops = {
	.name = "AMD Vermeer SoC",
};
