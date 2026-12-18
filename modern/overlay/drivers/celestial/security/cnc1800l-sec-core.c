// SPDX-License-Identifier: GPL-2.0-only
/* Source replacement for the low-level register protocol in the SDK's GPL
 * cncsec.ko. The source was not included in that SDK. Behavior is recovered
 * from the original ELF and checked by executing its ARM code independently.
 * No opaque kernel code is linked here, and no keys/data are synthesized.
 */
#include "cnc1800l-sec-core.h"
#ifdef CNC_SEC_STANDALONE
#include <stdio.h>
#include <string.h>
#else
#include <linux/kernel.h>
#include <linux/string.h>
#endif

#define MB_COMMAND 0
#define MB_INDEX 4
#define MB_DATA 8
#define MB_STATUS 28
#define MB_MAX_ATTEMPTS 200001U

static u32 sec_read(struct cnc_sec_io *io, enum cnc_sec_region region, u32 offset)
{
	return io->read(io->context, region, offset);
}

static void sec_write(struct cnc_sec_io *io, enum cnc_sec_region region, u32 offset, u32 value)
{
	io->write(io->context, region, offset, value);
}

static int sec_wait(struct cnc_sec_io *io, unsigned int offset, bool complete)
{
	unsigned int attempt = 0;

	while (!!(sec_read(io, CNC_SEC_MAILBOX, offset) & CNC_SEC_MB_BUSY) != complete) {
		if (attempt == MB_MAX_ATTEMPTS || io->wait(io->context, attempt++))
			return -1;
	}
	return 0;
}

/* The caller serializes the entire mailbox transaction, not individual words. */
static int sec_request(struct cnc_sec_io *io, u32 command)
{
	sec_write(io, CNC_SEC_MAILBOX, MB_STATUS, 0);
	sec_write(io, CNC_SEC_MAILBOX, MB_COMMAND, command);
	if (sec_wait(io, MB_STATUS, true))
		return -1;
	return sec_read(io, CNC_SEC_MAILBOX, MB_STATUS) & 0xffff;
}

void cnc_sec_reset(struct cnc_sec_io *io)
{
	u32 reset = sec_read(io, CNC_SEC_CLOCK, 0x200);

	sec_write(io, CNC_SEC_CLOCK, 0x200, reset & ~0x20U);
	sec_write(io, CNC_SEC_CLOCK, 0x200, reset | 0x20U);
	sec_write(io, CNC_SEC_CRYPTO, 8, 0xffffffffU);
	sec_write(io, CNC_SEC_CRYPTO, 4, 0);
	sec_write(io, CNC_SEC_CRYPTO, 12, 0);
}

void cnc_sec_term(struct cnc_sec_io *io)
{
	sec_write(io, CNC_SEC_CRYPTO, 8, 0xffffffffU);
	sec_write(io, CNC_SEC_CRYPTO, 4, 0);
	sec_write(io, CNC_SEC_CRYPTO, 32, 0);
}

static int sec_word_read(struct cnc_sec_io *io, u32 command, u32 index, u32 *value)
{
	if (!value || sec_wait(io, MB_COMMAND, false))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_INDEX, index);
	if (sec_request(io, command))
		return -1;
	*value = sec_read(io, CNC_SEC_MAILBOX, MB_DATA);
	sec_write(io, CNC_SEC_MAILBOX, MB_STATUS, 0);
	return 0;
}

static int sec_word_write(struct cnc_sec_io *io, u32 command, u32 index, u32 value)
{
	int ret;

	if (sec_wait(io, MB_COMMAND, false))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_INDEX, index);
	sec_write(io, CNC_SEC_MAILBOX, MB_DATA, value);
	ret = sec_request(io, command);
	if (ret)
		return ret < 0 ? -1 : -2;
	sec_write(io, CNC_SEC_MAILBOX, MB_STATUS, 0);
	return 0;
}

int cnc_sec_pv_read(struct cnc_sec_io *io, u32 index, u32 *value)
{
	return sec_word_read(io, 0x80000012, index, value);
}

int cnc_sec_pv_write(struct cnc_sec_io *io, u32 index, u32 value)
{
	return sec_word_write(io, 0x80000013, index, value);
}

int cnc_sec_otp_read(struct cnc_sec_io *io, u32 index, u32 *value)
{
	return sec_word_read(io, 0x80000014, index, value);
}

int cnc_sec_otp_write(struct cnc_sec_io *io, u32 index, u32 value)
{
	return sec_word_write(io, 0x80000015, index, value);
}

static unsigned int sec_pv_words(unsigned int bits)
{
	unsigned int bytes = (bits + 7) / 8;

	if (!bits || bits > 128)
		return 0;
	if (bytes <= 4)
		return 1;
	if (bytes == 8)
		return 2;
	if (bytes == 16)
		return 4;
	return 0;
}

int cnc_sec_pv_generic_read(struct cnc_sec_io *io, u32 index, u32 value[4], unsigned int bits)
{
	unsigned int words = sec_pv_words(bits), i;

	if (!value || !words || sec_wait(io, MB_COMMAND, false))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_INDEX, index);
	if (sec_request(io, 0x80000012))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_STATUS, 0);
	memset(value, 0, 4 * sizeof(*value));
	/* The original reads the most significant mailbox words first. */
	for (i = words; i > 0; i--)
		value[i - 1] = sec_read(io, CNC_SEC_MAILBOX, MB_DATA + (i - 1) * 4);
	return 0;
}

int cnc_sec_pv_generic_write(struct cnc_sec_io *io, u32 index, const u32 value[4], unsigned int bits)
{
	unsigned int words = sec_pv_words(bits), i;
	int ret;

	if (!value || !words || sec_wait(io, MB_COMMAND, false))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_INDEX, index);
	for (i = words; i > 0; i--)
		sec_write(io, CNC_SEC_MAILBOX, MB_DATA + (i - 1) * 4, value[i - 1]);
	ret = sec_request(io, 0x80000013);
	if (ret)
		return ret < 0 ? -1 : -2;
	sec_write(io, CNC_SEC_MAILBOX, MB_STATUS, 0);
	return 0;
}

int cnc_sec_key_write(struct cnc_sec_io *io, u32 command, u32 index, const u32 *key, unsigned int bytes)
{
	unsigned int i;

	if (!key || bytes > 16 || bytes % 4 || sec_wait(io, MB_COMMAND, false))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_INDEX, index);
	for (i = 0; i < bytes / 4; i++)
		sec_write(io, CNC_SEC_MAILBOX, MB_DATA + i * 4, key[i]);
	if (sec_request(io, command))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_STATUS, 0);
	return 0;
}

int cnc_sec_content_key_store(struct cnc_sec_io *io, u32 index)
{
	if (sec_wait(io, MB_COMMAND, false))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_INDEX, index);
	if (sec_request(io, 0x80000003))
		return -1;
	sec_write(io, CNC_SEC_MAILBOX, MB_STATUS, 0);
	return 0;
}

int cnc_sec_chip_revision(struct cnc_sec_io *io, char *buffer, unsigned int bytes)
{
	u32 revision;

	if (!buffer || bytes < 20 || sec_wait(io, MB_COMMAND, false))
		return -1;
	if (sec_request(io, 0x80000020))
		return -1;
	revision = sec_read(io, CNC_SEC_MAILBOX, 12);
	sec_write(io, CNC_SEC_MAILBOX, MB_STATUS, 0);
	snprintf(buffer, bytes, "CNC%04X%X", revision >> 16, revision & 0xffff);
	return 0;
}

int cnc_sec_software_version(char *buffer, unsigned int bytes)
{
	if (!buffer || bytes < 20)
		return -1;
	snprintf(buffer, bytes, "1.1.0.0");
	return 0;
}

static u32 sec_load_be32(const u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

int cnc_sec_set_crypto_mode(struct cnc_sec_io *io, unsigned int channel,
			    u32 mode, const u8 *iv, unsigned int iv_bytes, bool set_iv)
{
	u32 offset = channel * 0x100, control;

	if (channel >= CNC_SEC_CHANNELS)
		return -3;
	if ((mode & 0xff00) && set_iv) {
		if (!iv || ((mode & 0x30000) == 0x10000 && iv_bytes != 16) ||
		    (!(mode & 0xff0000) && iv_bytes != 8))
			return -3;
		/* SDK byte ordering differs for an 8-byte and 16-byte vector. */
		if (iv_bytes == 8) {
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x14, sec_load_be32(iv));
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x10, sec_load_be32(iv + 4));
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x18, 0);
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x1c, 0);
		} else {
			if (iv_bytes != 16)
				return -3;
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x1c, sec_load_be32(iv));
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x18, sec_load_be32(iv + 4));
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x14, sec_load_be32(iv + 8));
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x10, sec_load_be32(iv + 12));
		}
	}
	sec_write(io, CNC_SEC_CRYPTO, offset + 0x28, 0);
	control = ((mode & 0xff) << 9) | ((mode & 0x80000000U) >> 30) |
		  ((mode & 0x700) >> 2) | ((mode & 0xf0000) >> 14);
	if ((mode & 0xff00) && set_iv)
		control |= 1;
	sec_write(io, CNC_SEC_CRYPTO, offset + 0x28, control);
	return 0;
}

static void sec_store_be32(u8 *p, u32 word)
{
	p[0] = word >> 24;
	p[1] = word >> 16;
	p[2] = word >> 8;
	p[3] = word;
}

static u32 sec_load_le32(const u8 *p)
{
	return p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

int cnc_sec_get_crypto_iv(struct cnc_sec_io *io, unsigned int channel,
			 u32 mode, u8 *iv, unsigned int *iv_bytes)
{
	unsigned int length, i;
	u32 offset = channel * 0x100;

	if (channel >= CNC_SEC_CHANNELS || !iv_bytes || !*iv_bytes || !iv)
		return -3;
	length = (mode & 0x30000) == 0x10000 ? 16 : 8;
	if (*iv_bytes < length)
		return -3;
	*iv_bytes = length;
	if (!(mode & 0xff00))
		return 0;
	if (!(mode & 0xff0000)) {
		*iv_bytes = 8;
		sec_store_be32(iv, sec_read(io, CNC_SEC_CRYPTO, offset + 0x14));
		sec_store_be32(iv + 4, sec_read(io, CNC_SEC_CRYPTO, offset + 0x10));
	} else if ((mode & 0x30000) == 0x10000) {
		for (i = 0; i < 4; i++)
			sec_store_be32(iv + i * 4, sec_read(io, CNC_SEC_CRYPTO, offset + 0x1c - i * 4));
	}
	return 0;
}

int cnc_sec_set_host_key(struct cnc_sec_io *io, unsigned int channel,
			 u32 mode, const u8 *key, unsigned int bytes)
{
	u32 protection, words[4], offset = channel * 0x100;
	u32 first_low, first_high, second_low, second_high, a, b, c, d;
	unsigned int i;
	bool des = !(mode & 0xff0000), aes = (mode & 0x30000) == 0x10000;
	int ret;

	if (!key || channel >= CNC_SEC_CHANNELS || bytes != 16 || (!des && !aes))
		return -1;
	ret = cnc_sec_pv_read(io, 2, &protection);
	if (ret)
		return ret;
	for (i = 0; i < 4; i++)
		words[i] = sec_load_le32(key + i * 4);
	if (!protection)
		return cnc_sec_key_write(io, 0x80000004,
			0x80000000U | channel | (des ? 0x100U : 0U), words, bytes);
	if (aes) {
		for (i = 0; i < 4; i++)
			sec_write(io, CNC_SEC_CRYPTO, offset + 0x3c - i * 4,
				  sec_load_be32(key + i * 4));
		return 0;
	}
	/* The direct DES path removes byte parity and packs two keys into the
	 * accelerator's word layout. Its third key repeats the first, as in SDK.
	 */
	a = words[0]; b = words[1]; c = words[2]; d = words[3];
	first_low = ((a & 0x1e000000) << 3) | (b >> 25) |
		((b & 0xfe0000) >> 10) | ((b & 0xfe00) << 5) | ((b & 0xfe) << 20);
	first_high = ((a & 0xfe00) << 1) | ((a & 0xfe0000) >> 14) |
		(a >> 29) | ((a & 0xfe) << 16);
	second_low = ((d & 0xfe00) << 5) | ((d & 0xfe0000) >> 10) |
		(d >> 25) | ((d & 0xfe) << 20) | ((c & 0x1e000000) << 3);
	second_high = ((c & 0xfe00) << 1) | ((c & 0xfe0000) >> 14) |
		(c >> 29) | ((c & 0xfe) << 16);
	sec_write(io, CNC_SEC_CRYPTO, offset + 0x30, first_low);
	sec_write(io, CNC_SEC_CRYPTO, offset + 0x34, first_high);
	sec_write(io, CNC_SEC_CRYPTO, offset + 0x40, first_low);
	sec_write(io, CNC_SEC_CRYPTO, offset + 0x44, first_high);
	sec_write(io, CNC_SEC_CRYPTO, offset + 0x38, second_low);
	sec_write(io, CNC_SEC_CRYPTO, offset + 0x3c, second_high);
	return 0;
}

int cnc_sec_set_content_key(struct cnc_sec_io *io, unsigned int channel,
			    u32 mode, const u8 *session, const u8 *key, unsigned int bytes)
{
	u32 protection, words[8];
	unsigned int i;
	bool des = !(mode & 0xff0000), aes = (mode & 0x30000) == 0x10000;
	int ret;

	if (channel != 0 || !session || !key || bytes != 16 || (!des && !aes))
		return -1;
	ret = cnc_sec_pv_read(io, 2, &protection);
	if (ret)
		return ret;
	if (protection)
		return -2;
	for (i = 0; i < 8; i++)
		words[i] = sec_load_le32(session + i * 4);
	if (cnc_sec_key_write(io, 0x80000000, 1, words, 16) ||
	    cnc_sec_key_write(io, 0x80000001, 1, words + 4, 16))
		return -2;
	for (i = 0; i < 4; i++)
		words[i] = sec_load_le32(key + i * 4);
	if (cnc_sec_key_write(io, 0x80000002, 1, words, bytes))
		return -2;
	return cnc_sec_content_key_store(io, des ? 0x80000100 : 0x80000000);
}
