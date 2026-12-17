## SPDX-License-Identifier: GPL-2.0-only

CPPFLAGS_bootblock += -I$(src)/mainboard/$(MAINBOARDDIR)/include -DAMD_NONCAR_MAINBOARD_HOOKS

all-y += ezdebug.c
all-y += crumbs.c

bootblock-y += bootblock.c
romstage-y += romstage.c
ramstage-y += mainboard.c
ramstage-y += promontory_xhci.c
ramstage-y += setup.c
romstage-$(CONFIG_DRIVERS_OPTION_CFR) += ram_oc.c apcb_edit.c
ramstage-$(CONFIG_DRIVERS_OPTION_CFR) += ram_oc.c apcb_edit.c

# Whole 4 KiB APCB areas: the board's saved DDR4-3733 settings and MSI's clean 1.J5.
ifeq ($(CONFIG_DRIVERS_OPTION_CFR),y)
cbfs-files-y += apcb_saved.bin
apcb_saved.bin-file := ../blobs/apcb/apcb_saved.bin
apcb_saved.bin-type := raw
apcb_stock.bin-file := ../blobs/apcb/apcb_stock.bin
apcb_stock.bin-type := raw
cbfs-files-y += apcb_stock.bin
endif
ramstage-$(CONFIG_DRIVERS_OPTION_CFR) += cfr.c

# Keep the board ID areas from the vendor image for the Flash BIOS button.
VERMEER_VENDOR_REGIONS := MSI_ID MSI_TOP
