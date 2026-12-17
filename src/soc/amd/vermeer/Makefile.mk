# SPDX-License-Identifier: BSD-3-Clause

ifeq ($(CONFIG_SOC_AMD_VERMEER),y)

# Beware that all-y also adds the compilation unit to verstage on PSP
all-y		+= aoac.c
all-y		+= i2c.c

# all_x86-y adds the compilation unit to all stages that run on the x86 cores
all_x86-y	+= gpio.c
all_x86-y	+= uart.c

bootblock-y	+= early_fch.c
bootblock-y	+= espi_util.c

ramstage-y	+= fch.c
ramstage-y	+= memmap.c
ramstage-y	+= root_complex.c
ramstage-y	+= usb.c

smm-y		+= gpio.c
smm-y		+= root_complex.c
smm-$(CONFIG_DEBUG_SMI) += uart.c

CPPFLAGS_common += -I$(src)/soc/amd/vermeer/include
CPPFLAGS_common += -I$(src)/soc/amd/vermeer/acpi

endif # ($(CONFIG_SOC_AMD_VERMEER),y)
