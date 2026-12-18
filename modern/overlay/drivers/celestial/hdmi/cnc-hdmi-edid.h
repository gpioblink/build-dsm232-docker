/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_HDMI_EDID_H
#define CNC_HDMI_EDID_H

#include "cnc-hdmi-cec-edid.h"

struct cnc_hdmi_edid_io {
	void *context;
	int (*read_block)(void *, unsigned int, unsigned char *);
	void *(*allocate)(void *, unsigned int);
	void (*release)(void *, void *);
	int (*reset_segment)(void *);
};

struct cnc_hdmi_edid {
	unsigned char *data;
	unsigned int length;
	unsigned short physical;
	unsigned char hdmi, video_type;
};

static int cnc_hdmi_edid_checksum(const unsigned char *block)
{
	unsigned char sum = 0;
	unsigned int i;

	for (i = 0; i < 128; i++)
		sum += block[i];
	return sum == 0;
}

/* Transport, malformed data and allocation failures remain distinguishable.
 * Publish only a complete validated snapshot; retain the SDK's 255-block cap
 * (0xff extension count was its read-error sentinel and exceeds the raw ABI).
 */
static int cnc_hdmi_edid_acquire(const struct cnc_hdmi_edid_io *io,
				unsigned char input_type,
				struct cnc_hdmi_edid *result)
{
	static const unsigned char header[8] = {0,255,255,255,255,255,255,0};
	struct cnc_hdmi_edid found = { .physical = 0xffff };
	unsigned char base[128], confirm[128];
	unsigned int i, blocks;
	int error = -1;

	if (io->read_block(io->context, 0, base))
		goto out;
	error = -2;
	for (i = 0; i < 8; i++)
		if (base[i] != header[i])
			goto out;
	if (base[18] != 1 || base[126] == 255 ||
	    !cnc_hdmi_edid_checksum(base))
		goto out;
	blocks = (unsigned int)base[126] + 1;
	found.length = blocks * 128;
	found.data = io->allocate(io->context, found.length);
	if (!found.data) {
		error = -3;
		goto out;
	}
	for (i = 0; i < 128; i++)
		found.data[i] = base[i];
	for (i = 1; i < blocks; i++) {
		unsigned char *block = found.data + i * 128;
		struct cnc_hdmi_cec_address address;

		error = -1;
		if (io->read_block(io->context, i, block))
			goto out;
		error = -2;
		if (!cnc_hdmi_edid_checksum(block))
			goto out;
		/* Unknown extension formats remain raw data. The legacy TX
		 * supports CTA revisions through 3, including its HDMI VSDB.
		 * Block maps are not required to locate subsequent CTA blocks.
		 */
		if (block[0] != 2 || block[1] > 3)
			continue;
		if (cnc_hdmi_parse_cec(block, &address))
			goto out;
		if (!found.hdmi && address.hdmi) {
			found.hdmi = 1;
			found.physical = address.physical;
			if (input_type)
				found.video_type = block[3] & 0x20 ? 1 :
						   block[3] & 0x10 ? 2 : 0;
		}
	}
	/* A sink/advertisement change during the read must not combine a
	 * previous base block with a new set of extension blocks.
	 */
	error = -1;
	if (io->read_block(io->context, 0, confirm))
		goto out;
	error = -2;
	for (i = 0; i < 128; i++)
		if (confirm[i] != base[i])
			goto out;
	error = 0;
out:
	if (io->reset_segment(io->context))
		error = -1;
	if (error) {
		if (found.data)
			io->release(io->context, found.data);
		return error;
	}
	*result = found;
	return 0;
}

#endif
