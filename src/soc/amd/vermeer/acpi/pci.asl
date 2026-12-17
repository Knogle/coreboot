/* SPDX-License-Identifier: GPL-2.0-only */

#include <soc/amd/common/acpi/pci_template.asl>

/*
 * Keep name in sync with SSDT generator pcie_gpp_acpi_name()!
 * Currently the name is hex representation of dev->path.pci.devfn.
 */

/* Root complex */
Device (GNB)
{
	Name (_ADR, 0)
	Method (_STA, 0, NotSerialized)
	{
		Return (0x0F)
	}

	/* Add opregion to host bridge needed for ACP driver.
	 *
	 * This is used by an ACPI method in the ACP's ACPI code to access different mailbox
	 * interfaces in the hardware. Some ACP drivers will use that to both notify the PSP
	 * that the DSP firmware has been loaded, so that the PSP can validate the firmware
	 * and set the qualifier bit to enable running it, and to configure the ACP's clock
	 * source.
	 *
	 * As this SMN access is not arbitrated and there may be other drivers or parts of
	 * the firmware attempting to use the SMN access register pair, there is a risk of
	 * conflict / incorrect data, but given the frequency and duration of accesses, the
	 * risk is deemed to be quite low.
	 */
	OperationRegion (PSMN, PCI_Config, 0x00, 0x100)
	Field(PSMN, AnyAcc, NoLock, Preserve) {
		Offset (0xB8),
		SMNA,   32,
		SMND,   32,
	}
}

/* Matisse/Vermeer PCIe GPP bridges (chipset.cb). Each gets STAT and a _PRT from
   the SSDT (amd_*_pcie_gpp_ops); without them Linux in ACPI mode cannot route
   INTx behind 01.3/03.1/07.1/08.1 (HD audio, 2026-11-04). */
ACPI_PCI_DEV(GP09, 1, 1)
ACPI_PCI_DEV(GP0A, 1, 2)
ACPI_PCI_DEV(GP0B, 1, 3)
ACPI_PCI_DEV(GP0C, 1, 4)
ACPI_PCI_DEV(GP0D, 1, 5)
ACPI_PCI_DEV(GP0E, 1, 6)
ACPI_PCI_DEV(GP0F, 1, 7)

ACPI_PCI_DEV(GP11, 2, 1)

ACPI_PCI_DEV(GP19, 3, 1)
ACPI_PCI_DEV(GP1A, 3, 2)
ACPI_PCI_DEV(GP1B, 3, 3)
ACPI_PCI_DEV(GP1C, 3, 4)
ACPI_PCI_DEV(GP1D, 3, 5)
ACPI_PCI_DEV(GP1E, 3, 6)
ACPI_PCI_DEV(GP1F, 3, 7)

ACPI_PCI_DEV(GP21, 4, 1)

/* Internal GPP bridges */
ACPI_PCI_DEV(GP39, 7, 1)
ACPI_PCI_DEV(GP41, 8, 1)
ACPI_PCI_DEV(GP42, 8, 2)
ACPI_PCI_DEV(GP43, 8, 3)
