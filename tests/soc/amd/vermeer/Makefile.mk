# SPDX-License-Identifier: GPL-2.0-only

tests-y += vermeer-io-test

vermeer-io-test-srcs += tests/soc/amd/vermeer/io-test.c
vermeer-io-test-srcs += src/soc/amd/vermeer/root_complex.c
vermeer-io-test-srcs += src/soc/amd/vermeer/pci_windows.c
vermeer-io-test-srcs += src/soc/amd/common/block/data_fabric/mmio.c
vermeer-io-test-srcs += src/soc/amd/common/block/root_complex/root_complex.c
vermeer-io-test-srcs += src/soc/amd/common/block/root_complex/iohc_czn.c
vermeer-io-test-srcs += src/soc/amd/common/block/data_fabric/pci_segment_single.c
vermeer-io-test-srcs += src/device/device_util.c tests/stubs/die.c tests/stubs/console.c
vermeer-io-test-cflags += -Isrc/soc/amd/vermeer/include
vermeer-io-test-cflags += -Isrc/soc/amd/common/block/include
vermeer-io-test-cflags += -include tests/soc/amd/include/mock-pci.h
vermeer-io-test-config += CONFIG_ECAM_MMCONF_BASE_ADDRESS=0xf8000000

tests-y += vermeer-apob-test

vermeer-apob-test-srcs += tests/soc/amd/vermeer/apob-test.c
vermeer-apob-test-srcs += src/soc/amd/vermeer/apob.c
vermeer-apob-test-srcs += src/lib/memrange.c src/device/device_util.c tests/stubs/console.c
vermeer-apob-test-cflags += -Isrc/soc/amd/vermeer/include
vermeer-apob-test-cflags += -Isrc/soc/amd/common/block/include
