/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CNC1800L_SECURITY_H
#define _LINUX_CNC1800L_SECURITY_H
#include <linux/types.h>

/* Eight transport channels, odd/even slots 0..15, exactly eight key bytes.
 * Shares the complete mailbox transaction lock with sec_io/crypto_chl*.
 * Returns -ENODEV when the real security provider is unavailable.
 */
int cnc1800l_sec_set_descrambler_key(unsigned int slot, const u8 key[8]);
#endif
