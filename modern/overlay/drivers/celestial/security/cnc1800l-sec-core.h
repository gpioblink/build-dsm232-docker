/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC1800L_SEC_CORE_H
#define CNC1800L_SEC_CORE_H

#ifdef CNC_SEC_STANDALONE
#include <stdint.h>
#include <stdbool.h>
typedef uint32_t u32;
typedef uint8_t u8;
#else
#include <linux/types.h>
#endif

enum cnc_sec_region {
	CNC_SEC_CRYPTO,
	CNC_SEC_MAILBOX,
	CNC_SEC_CLOCK,
	CNC_SEC_XPORT,
};

struct cnc_sec_io {
	u32 (*read)(void *context, enum cnc_sec_region region, u32 offset);
	void (*write)(void *context, enum cnc_sec_region region, u32 offset, u32 value);
	/* Called only while waiting for firmware. Return nonzero to time out.
	 * Kernel integration supplies a wall-clock deadline and sleep/backoff;
	 * the standalone differential test supplies a synthetic delay counter.
	 */
	int (*wait)(void *context, unsigned int attempt);
	void *context;
};

#define CNC_SEC_CHANNELS 3
#define CNC_SEC_MB_BUSY 0x80000000U

void cnc_sec_reset(struct cnc_sec_io *io);
void cnc_sec_term(struct cnc_sec_io *io);
int cnc_sec_pv_read(struct cnc_sec_io *io, u32 index, u32 *value);
int cnc_sec_pv_write(struct cnc_sec_io *io, u32 index, u32 value);
int cnc_sec_otp_read(struct cnc_sec_io *io, u32 index, u32 *value);
int cnc_sec_otp_write(struct cnc_sec_io *io, u32 index, u32 value);
int cnc_sec_pv_generic_read(struct cnc_sec_io *io, u32 index, u32 value[4], unsigned int bits);
int cnc_sec_pv_generic_write(struct cnc_sec_io *io, u32 index, const u32 value[4], unsigned int bits);
int cnc_sec_key_write(struct cnc_sec_io *io, u32 command, u32 index, const u32 *key, unsigned int bytes);
int cnc_sec_content_key_store(struct cnc_sec_io *io, u32 index);
int cnc_sec_chip_revision(struct cnc_sec_io *io, char *buffer, unsigned int bytes);
int cnc_sec_software_version(char *buffer, unsigned int bytes);
int cnc_sec_set_crypto_mode(struct cnc_sec_io *io, unsigned int channel,
			    u32 mode, const u8 *iv, unsigned int iv_bytes, bool set_iv);
int cnc_sec_get_crypto_iv(struct cnc_sec_io *io, unsigned int channel,
			 u32 mode, u8 *iv, unsigned int *iv_bytes);
int cnc_sec_set_host_key(struct cnc_sec_io *io, unsigned int channel,
			 u32 mode, const u8 *key, unsigned int bytes);
int cnc_sec_set_content_key(struct cnc_sec_io *io, unsigned int channel,
			    u32 mode, const u8 *session, const u8 *key, unsigned int bytes);

#endif
