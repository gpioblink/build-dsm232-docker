/* SPDX-License-Identifier: GPL-2.0-only */
/* Cavium/Celestial 512-byte, 24-bit hardware Hamming syndrome decoder.
 * Preserves the bit ordering in DSM232's GPL cnc_nand.c (Xiaodong Fan).
 * Kept independent of kernel APIs for exhaustive host-side regression tests.
 */
#ifndef CNC1800L_ECC_H
#define CNC1800L_ECC_H
static inline int cnc1800l_correct_syndrome(unsigned char *data,
					 unsigned int difference)
{
	unsigned int bit, byte;

	if (!difference)
		return 0;
	if ((((difference >> 1) ^ difference) & 0x555555) == 0x555555) {
		bit = ((difference >> 19) & 1) |
		      ((difference >> 20) & 2) | ((difference >> 21) & 4);
		byte = ((difference >> 9) & 0x100) | (difference & 0x80) |
		       ((difference << 1) & 0x40) | ((difference << 2) & 0x20) |
		       ((difference << 3) & 0x10) | ((difference >> 12) & 8) |
		       ((difference >> 11) & 4) | ((difference >> 10) & 2) |
		       ((difference >> 9) & 1);
		data[byte] ^= 1U << bit;
		return 1;
	}
	if (!(difference & (difference - 1)))
		return 1;
	return -EBADMSG;
}
#endif
