# SPDX-License-Identifier: BSD-3-Clause

ifeq ($(CONFIG_SOC_AMD_VERMEER),y)

CPPFLAGS_common += -I$(src)/soc/amd/vermeer/include

endif
