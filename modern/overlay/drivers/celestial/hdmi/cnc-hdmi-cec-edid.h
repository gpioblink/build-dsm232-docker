/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_HDMI_CEC_EDID_H
#define CNC_HDMI_CEC_EDID_H

struct cnc_hdmi_cec_address {
	unsigned short physical;
	unsigned char hdmi;
};

/* A complete, already acquired 128-byte CTA block. Keep the SDK's revision
 * policy and byte return ABI. Validate the whole collection before publishing
 * any address. Neither padding, another vendor's payload nor the checksum is
 * a data-block header. A zero DTD offset means no data-block collection.
 */
static int cnc_hdmi_parse_cec(const unsigned char *data,
			      struct cnc_hdmi_cec_address *result)
{
	struct cnc_hdmi_cec_address found = { 0, 0 };
	unsigned int offset, end, length, tag;

	if (!data || data[0] != 2 || data[1] > 3)
		return -1;
	end = data[2];
	if (end && (end < 4 || end > 127))
		return -1;
	for (offset = 4; offset < end; offset += length) {
		tag = data[offset] >> 5;
		length = data[offset++] & 31;
		if (length > end - offset)
			return -1;
		/* HDMI VSDB: three little-endian OUI bytes and two PA bytes.
		 * Other vendor blocks, including HDMI Forum VSDB, carry no PA
		 * at this position. Short blocks cannot provide an address.
		 */
		if (!found.hdmi && tag == 3 && length >= 5 &&
		    data[offset] == 3 && data[offset + 1] == 12 &&
		    data[offset + 2] == 0) {
			found.hdmi = 1;
			found.physical = (data[offset + 3] << 8) |
					 data[offset + 4];
		}
	}
	*result = found;
	return 0;
}

#endif
