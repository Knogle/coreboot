/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef AMD_VERMEER_SMU_H
#define AMD_VERMEER_SMU_H

/*
 * MP1 SMU mailbox register offsets in SMN. Matisse/Vermeer use different offsets
 * than Renoir/Cezanne (as used by the ryzen_smu Linux driver for this family).
 * TODO: the message IDs below are Cezanne's and are unverified on Vermeer.
 */
#define SMN_SMU_MESG_ID		0x3b10530
#define SMN_SMU_MESG_RESP	0x3b1057c
#define SMN_SMU_MESG_ARGS_BASE	0x3b109c4

#define SMU_NUM_ARGS		6

enum smu_message_id {
	SMC_MSG_GET_SMU_VERSION = 0x02,
	SMC_MSG_ENABLE_SMU_FEATURES = 0x03,
	SMC_MSG_SET_POWERPLAY_ADDRESS = 0x05,
	SMC_MSG_IMPORT_POWERPLAY = 0x10,
	SMC_MSG_GET_TDP_TJMAX = 0x23,
	SMC_MSG_SET_TCTL_LIMIT = 0x3e,
	/* Confirmed in the installed 1.J5 SmuV11PeiVMR DXIO service wrapper. */
	SMC_MSG_DXIO_SERVICE = 0x08,
	/*
	 * 1.J5 FchHuashanPei FchHSXhciInitBootProgram (09dc7ea7) on Matisse/Vermeer:
	 * 0x13 = UsbConfigUpdate {SMN address, mask, value, flags}, ending with
	 * {0, 0, 0, 0xc0000001}; then 0x0a with no arguments.
	 */
	SMC_MSG_USB_INIT = 0x0a,
	SMC_MSG_USB_CONFIG_UPDATE = 0x13,
	SMC_MSG_S3ENTRY = 0x0b,
	SMC_MSG_USBS3ENTRY = 0x27,
};

/*
 * Request the SMU put system into S3, S4, or S5. On entry, SlpTyp determines S-State and
 * SlpTypeEn gets set by the SMU. Function does not return if successful.
 */
void smu_sx_entry(void);

#endif /* AMD_VERMEER_SMU_H */
