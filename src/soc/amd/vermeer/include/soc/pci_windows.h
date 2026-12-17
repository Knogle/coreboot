/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef AMD_VERMEER_PCI_WINDOWS_H
#define AMD_VERMEER_PCI_WINDOWS_H

/* 1.J5 PcieConfigurationInit at 09e450ce assigns RBIndex 3 on AM4. */
#define VERMEER_NBIO_HW_INDEX 3U
#define VERMEER_NBIO_SMN_OFFSET (VERMEER_NBIO_HW_INDEX << 20)
#define VERMEER_IOHC_MISC_SMN_BASE (0x13b10000U + VERMEER_NBIO_SMN_OFFSET)

struct device;
void vermeer_init_pci_windows(struct device *domain);
void vermeer_nbio_set_top_of_memory(void);
void vermeer_init_interrupt_routing(void);
void vermeer_check_external_links(void);
void vermeer_dxio_init(void);
bool vermeer_dxio_set_chipset_speed(unsigned int speed);
bool vermeer_dxio_set_engine_speed(unsigned int index, unsigned int speed);
/* 0: x16, 1: x8x8, 2: x8x4x4, 3: x4x4x4x4 on the graphics slot. Weak default: x16. */
unsigned int vermeer_pcie_slot_mode(void);
/* True adds the above-4G PCI window that large (resizable) BARs need. Weak: false. */
bool vermeer_above_4g_window(void);

#endif
