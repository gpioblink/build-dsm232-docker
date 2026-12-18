/* Inspect the HDMI sink's advertised PCM capability. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum pcm48_capability { PCM48_UNKNOWN, PCM48_ABSENT, PCM48_STEREO };

static inline bool edid_checksum_valid(const uint8_t *block)
{
	unsigned int sum = 0;

	for (size_t i = 0; i < 128; i++)
		sum += block[i];
	return (sum & 0xffU) == 0;
}

static inline enum pcm48_capability edid_pcm48_stereo(const uint8_t *edid, size_t length)
{
	static const uint8_t header[] = {0, 255, 255, 255, 255, 255, 255, 0};

	if (!edid || length < 128 || memcmp(edid, header, sizeof(header)) ||
	    !edid_checksum_valid(edid) || (size_t)edid[126] + 1 > length / 128)
		return PCM48_UNKNOWN;
	for (unsigned int n = 1; n <= edid[126]; n++) {
		const uint8_t *block = edid + 128 * n;

		if (!edid_checksum_valid(block))
			return PCM48_UNKNOWN;
		if (block[0] != 2 || block[1] < 3)
			continue;
		/* CEA basic audio includes two-channel 48 kHz LPCM. */
		if (block[3] & 0x40)
			return PCM48_STEREO;
		unsigned int end = block[2];
		if (!end)
			continue;
		if (end < 4 || end > 127)
			return PCM48_UNKNOWN;
		for (unsigned int at = 4; at < end;) {
			unsigned int tag = block[at] >> 5;
			unsigned int size = block[at++] & 0x1f;

			if (size > end - at)
				return PCM48_UNKNOWN;
			if (tag == 1) {
				for (unsigned int i = at; i + 2 < at + size; i += 3) {
					/* LPCM, at least two channels, 48 kHz, 16 bits. */
					if (((block[i] >> 3) & 0x0f) == 1 && (block[i] & 7) &&
					    (block[i + 1] & 4) && (block[i + 2] & 1))
						return PCM48_STEREO;
				}
			}
			at += size;
		}
	}
	return PCM48_ABSENT;
}


static inline bool media_is_16_9(int width, int height, int numerator, int denominator)
{
	if (width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
	    numerator <= 0 || denominator <= 0)
		return false;
	return (uint64_t)width * numerator * 9 == (uint64_t)height * denominator * 16;
}
