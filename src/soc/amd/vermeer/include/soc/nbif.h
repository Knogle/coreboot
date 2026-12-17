/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef AMD_VERMEER_NBIF_H
#define AMD_VERMEER_NBIF_H

#include <commonlib/helpers.h>

#define NBIF_NTB_ID		0x10434200
#define NBIF_PTDMA0_ID		0x10434400
#define NBIF_PTDMA1_ID		0x10834400
#define NBIF_FUNCTION_ENABLE	BIT(28)

#define NBIF_IRQ_ENABLE		0x1083a008
#define NBIF_XHCI_IRQ		BIT(3)
#define NBIF_HDA_IRQ		BIT(4)
#define NBIF_SATA1_IRQ		BIT(16)

#endif
