/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef VERMEER_CHIP_H
#define VERMEER_CHIP_H

#include <amdblocks/chip.h>
#include <amdblocks/i2c.h>
#include <gpio.h>
#include <soc/i2c.h>
#include <soc/southbridge.h>
#include <drivers/i2c/designware/dw_i2c.h>
#include <types.h>

struct soc_amd_vermeer_config {
	struct soc_amd_common_config common_config;
	u8 i2c_scl_reset;
	struct dw_i2c_bus_config i2c[I2C_CTRLR_COUNT];
	struct i2c_pad_control i2c_pad[I2C_CTRLR_COUNT];
};

typedef struct soc_amd_vermeer_config soc_amd_config_t;

#endif /* VERMEER_CHIP_H */
