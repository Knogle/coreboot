# SPDX-License-Identifier: BSD-3-Clause

ifeq ($(CONFIG_SOC_AMD_VERMEER),y)

# Beware that all-y also adds the compilation unit to verstage on PSP

# all_x86-y adds the compilation unit to all stages that run on the x86 cores

ramstage-y	+= memmap.c
ramstage-y	+= root_complex.c

smm-y		+= root_complex.c

CPPFLAGS_common += -I$(src)/soc/amd/vermeer/include
CPPFLAGS_common += -I$(src)/soc/amd/vermeer/acpi

endif # ($(CONFIG_SOC_AMD_VERMEER),y)
