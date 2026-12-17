/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpigen_pci.h>
#include <amdblocks/acpi.h>
#include <amdblocks/data_fabric.h>
#include <amdblocks/root_complex.h>
#include <console/console.h>
#include <device/device.h>
#include <device/pci.h>
#include <drivers/amd/opensil/opensil.h>
#include <soc/irq_probe.h>
#include <soc/cpu.h>
#include <soc/pci_windows.h>
#include <soc/pci_devs.h>
#include <soc/southbridge.h>
#include <types.h>
#include "chip.h"

static void vermeer_domain_read_resources(struct device *domain)
{
	vermeer_init_pci_windows(domain);
	amd_pci_domain_read_resources(domain);
}

static const char *soc_acpi_name(const struct device *dev)
{
	if (dev->path.type == DEVICE_PATH_DOMAIN)
		return "PCI0";

	if (dev->path.type != DEVICE_PATH_PCI)
		return NULL;

	printk(BIOS_WARNING, "Unknown PCI device: dev: %d, fn: %d\n",
	       PCI_SLOT(dev->path.pci.devfn), PCI_FUNC(dev->path.pci.devfn));
	return NULL;
};

struct device_operations vermeer_pci_domain_ops = {
	.read_resources	= vermeer_domain_read_resources,
	.set_resources	= pci_domain_set_resources,
	.scan_bus	= amd_pci_domain_scan_bus,
	.init		= amd_pci_domain_init,
	.acpi_name	= soc_acpi_name,
	.acpi_fill_ssdt	= amd_pci_domain_fill_ssdt,
};

static void soc_init(void *chip_info)
{
	default_dev_ops_root.write_acpi_tables = soc_acpi_write_tables;

	vermeer_irq_probe("before AP release");
	if (CONFIG(VERMEER_RELEASE_APS))
		vermeer_release_aps();
	vermeer_irq_probe("after AP release");

	/* DXIO must not depend on inherited legacy I/O routing during reconfiguration. */
	struct device *domain;
	for (domain = all_devices; domain; domain = domain->next)
		if (domain->path.type == DEVICE_PATH_DOMAIN &&
		    domain->path.domain.domain_id == 0)
			break;
	if (!domain)
		die("Vermeer: domain 0 missing before DXIO\n");
	vermeer_init_pci_windows(domain);

	vermeer_nbio_set_top_of_memory();
	vermeer_init_interrupt_routing();
	vermeer_irq_probe("after interrupt routing");
	amd_opensil_silicon_init();
	vermeer_check_external_links();
	vermeer_irq_probe("after DXIO");

	data_fabric_print_mmio_conf();

	fch_init(chip_info);
	vermeer_irq_probe("after fch_init");
}

static void soc_final(void *chip_info)
{
	fch_final(chip_info);
}

struct chip_operations soc_amd_vermeer_ops = {
	.name = "AMD Vermeer SoC",
	.init = soc_init,
	.final = soc_final
};
