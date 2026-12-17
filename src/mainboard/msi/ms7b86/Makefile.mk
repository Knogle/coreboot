## SPDX-License-Identifier: GPL-2.0-only

all-y += ezdebug.c

bootblock-y += bootblock.c

# Keep the board ID areas from the vendor image for the Flash BIOS button.
VERMEER_VENDOR_REGIONS := MSI_ID MSI_TOP
