## SPDX-License-Identifier: GPL-2.0-only

CPPFLAGS_bootblock += -I$(src)/mainboard/$(MAINBOARDDIR)/include -DAMD_NONCAR_MAINBOARD_HOOKS

all-y += ezdebug.c
all-y += crumbs.c

bootblock-y += bootblock.c

# Keep the board ID areas from the vendor image for the Flash BIOS button.
VERMEER_VENDOR_REGIONS := MSI_ID MSI_TOP
