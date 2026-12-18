/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_I2C_CNC1800L_H
#define _LINUX_I2C_CNC1800L_H
#include <linux/types.h>

/* Legacy /dev/cs_i2c* and EEPROM ABI, using the same adapter bus lock. */
int cnc1800l_i2c_legacy_xfer(unsigned int bus, u8 chip, bool fast,
			   u32 offset, unsigned int alen, u8 *buf,
			   unsigned int len, bool read);
#endif
