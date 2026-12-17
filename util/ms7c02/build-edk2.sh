#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -eo pipefail
export WORKSPACE="$PWD"
export PACKAGES_PATH="$PWD/mrchromebox"
export EDK_TOOLS_PATH="$PACKAGES_PATH/BaseTools"
export PATH="${TOOL_PREFIX:-/tools}/bin:$PATH"
export SOURCE_DATE_EPOCH=1790252472
export TZ=UTC
make -C "$EDK_TOOLS_PATH" -j"${JOBS:-16}"
mkdir -p Conf
source "$PACKAGES_PATH/edksetup.sh"
build -a IA32 -a X64 -b RELEASE -p UefiPayloadPkg/UefiPayloadPkg.dsc -t GCC -n "${JOBS:-16}" -q -s \
    -D BOOTLOADER=COREBOOT -D BOOTSPLASH_IMAGE=TRUE -D CPU_TIMER_LIB_ENABLE=FALSE \
    -D TIMER_SUPPORT=LAPIC --pcd gEfiMdePkgTokenSpaceGuid.PcdFSBClock=100000000 \
    -D LOAD_OPTION_ROMS=TRUE -D PLATFORM_BOOT_TIMEOUT=0 -D PRIORITIZE_INTERNAL=TRUE \
    -D PS2_KEYBOARD_ENABLE=TRUE -D SD_MMC_TIMEOUT=10000 -D SHELL_TYPE=NONE \
    -D SIO_BUS_ENABLE=TRUE -D SMM_SUPPORT=FALSE -D USE_CBMEM_FOR_CONSOLE=FALSE \
    --pcd gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiDefaultOemId=COREv4 \
    --pcd gEfiMdeModulePkgTokenSpaceGuid.PcdConOutColumn=0 \
    --pcd gEfiMdeModulePkgTokenSpaceGuid.PcdConOutRow=0 \
    --pcd gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutColumn=0 \
    --pcd gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutRow=0 \
    --pcd gEfiMdeModulePkgTokenSpaceGuid.PcdSmbiosDocRev=0x0 \
    --pcd gEfiMdeModulePkgTokenSpaceGuid.PcdSmbiosVersion=0x0300 \
    --pcd gEfiMdePkgTokenSpaceGuid.PcdPciExpressBaseAddress=0xf0000000 \
    --pcd gEfiMdePkgTokenSpaceGuid.PcdPciExpressBaseSize=0x08000000 \
    --pcd gPcAtChipsetPkgTokenSpaceGuid.PcdInitialValueRtcRegisterD=0x80 \
    --pcd gUefiCpuPkgTokenSpaceGuid.PcdFirstTimeWakeUpAPsBySipi=FALSE \
    -D BUILD_ARCH=X64 -y "$WORKSPACE/Build/UefiPayloadPkgX64/UEFIPAYLOAD.txt"
