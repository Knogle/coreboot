## SPDX-License-Identifier: GPL-2.0-only

CPPFLAGS_bootblock += -I$(src)/mainboard/$(MAINBOARDDIR)/include -DAMD_NONCAR_MAINBOARD_HOOKS

all-y += ezdebug.c
all-y += crumbs.c

bootblock-y += bootblock.c
romstage-y += romstage.c
ramstage-y += mainboard.c
ramstage-y += promontory_xhci.c
ramstage-y += setup.c
ramstage-$(CONFIG_MS7B86_FTPM_EXPERIMENT) += ftpm.c
smm-$(CONFIG_MS7B86_FTPM_EXPERIMENT) += ftpm.c
romstage-$(CONFIG_DRIVERS_OPTION_CFR) += ram_oc.c apcb_edit.c
ramstage-$(CONFIG_DRIVERS_OPTION_CFR) += ram_oc.c apcb_edit.c

# Whole 4 KiB APCB areas: the board's saved DDR4-3733 settings and MSI's clean 1.J5.
ifeq ($(CONFIG_DRIVERS_OPTION_CFR),y)
MS7B86_APCB_DIR ?= ../blobs/apcb
cbfs-files-y += apcb_saved.bin
apcb_saved.bin-file := $(MS7B86_APCB_DIR)/apcb_saved.bin
apcb_saved.bin-type := raw
apcb_stock.bin-file := $(MS7B86_APCB_DIR)/apcb_stock.bin
apcb_stock.bin-type := raw
cbfs-files-y += apcb_stock.bin
endif
ramstage-$(CONFIG_DRIVERS_OPTION_CFR) += cfr.c

# Keep the board ID areas from the vendor image for the Flash BIOS button.
VERMEER_VENDOR_REGIONS := MSI_ID MSI_TOP

ifeq ($(CONFIG_MS7B86_FTPM_EXPERIMENT),y)
VERMEER_AMDFW_REGIONS := AMDFW PSP_NVRAM PSP_RPMC_NVRAM AMDFW_GAP RW_MRC_CACHE AMDFW_HI
endif

ifeq ($(CONFIG_MS7C02_SERIAL_UPDATE),y)
ramstage-y += ms7c02_power.c ms7c02_io.c
ramstage-y += update/monitor.c update/auth.c update/flash.c update/receive.c
ramstage-generic-ccopts += -I$(top)/3rdparty/vboot/firmware/2lib/include
endif

ramstage-$(CONFIG_MS7C02_M2_SATA) += ms7c02_sata.c
