/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../overlay/drivers/mtd/nand/raw/cnc1800l-ecc.h"

/* Independent address-parity construction for the vendor ECC bit ordering.
 * Each parity pair contains the address bit and its complement.
 */
static unsigned int syndrome(unsigned int byte, unsigned int bit)
{
	static const unsigned int byte_positions[] = {9, 11, 13, 15, 1, 3, 5, 7, 17};
	unsigned int result = 0, n;
	for (n = 0; n < 9; n++)
		result |= 1U << (byte_positions[n] - !(byte & (1U << n)));
	for (n = 0; n < 3; n++)
		result |= 1U << (19 + n * 2 - !(bit & (1U << n)));
	return result;
}

int main(void)
{
	unsigned int syndromes[4096], a, b;
	unsigned char data[512], expected[512];
	memset(expected, 0xa5, sizeof(expected));
	for (a = 0; a < 4096; a++) {
		syndromes[a] = syndrome(a / 8, a % 8);
		memcpy(data, expected, sizeof(data));
		data[a / 8] ^= 1U << (a % 8);
		assert(cnc1800l_correct_syndrome(data, syndromes[a]) == 1);
		assert(!memcmp(data, expected, sizeof(data)));
	}
	for (a = 0; a < 24; a++) {
		memcpy(data, expected, sizeof(data));
		assert(cnc1800l_correct_syndrome(data, 1U << a) == 1);
		assert(!memcmp(data, expected, sizeof(data)));
	}
	memcpy(data, expected, sizeof(data));
	assert(cnc1800l_correct_syndrome(data, 0) == 0);
	for (a = 0; a < 4096; a++)
		for (b = 0; b < a; b++)
			assert(cnc1800l_correct_syndrome(data, syndromes[a] ^ syndromes[b]) == -EBADMSG);
	assert(!memcmp(data, expected, sizeof(data)));
	puts("PASS: 4096 data-bit corrections, 24 ECC-bit faults, 8386560 double-bit syndromes");
	return 0;
}
