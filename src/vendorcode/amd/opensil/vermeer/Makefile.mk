## SPDX-License-Identifier: GPL-2.0-only

# Native replacement for openSIL on Vermeer, for which AMD has published no openSIL.
# The MPIO hooks are still the stub's.

subdirs-y += ../stub/mpio

romstage-y += romstage.c

ramstage-y += ramstage.c
