# SPDX-License-Identifier: BSD-3-Clause

ifeq ($(CONFIG_SOC_AMD_VERMEER),y)

ramstage-y += apob.c
ramstage-y += chip.c
ramstage-y += memmap.c
ramstage-y += pci_windows.c
ramstage-y += root_complex.c
smm-y += root_complex.c

CPPFLAGS_common += -I$(src)/soc/amd/vermeer/include

endif
