/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_HDMI_DDC_H
#define CNC_HDMI_DDC_H

/* The transmitter uses its own byte-wide master-DDC FIFO. These are the
 * existing SDK register/packet operations, also used by the native driver.
 */
struct cnc_hdmi_ddc_io {
	unsigned char (*read_byte)(unsigned char, unsigned char);
	unsigned char (*write_byte)(unsigned char, unsigned char, unsigned char);
	void (*read_block)(unsigned char, unsigned char, unsigned char, unsigned char *);
	void (*write_block)(unsigned char, unsigned char, unsigned char, unsigned char *);
	int (*sleep_us)(unsigned int);
	unsigned int poll_delay_us;
	void (*send_cp)(unsigned char);
	void (*encryption)(unsigned char);
};

/* header is the SDK MDDCType's seven leading byte fields. Preserve successful
 * command/FIFO ordering and the existing NOACK vs abort/clock recovery policy.
 * Remaining length stays observable in header[3]. The byte-oriented callers
 * do not support a nonzero high count; never silently truncate it.
 */
static int cnc_hdmi_ddc_read(const struct cnc_hdmi_ddc_io *io,
			    unsigned char *header, unsigned char *data)
{
	unsigned int budget;
	unsigned char status;

	if (!header || header[4] || (header[3] && !data))
		return -1;
	if (!header[3])
		return 0;
	budget = (unsigned int)header[3] + 3;
	io->write_byte(0x39, 0xf3, 0x09);
	io->write_block(0x39, 0xed, 5, header);
	io->write_block(0x39, 0xf3, 1, header + 6);
	while (header[3] && budget) {
		if (io->read_byte(0x39, 0xf5)) {
			io->read_block(0x39, 0xf4, 1, data++);
			header[3]--;
		} else {
			io->sleep_us(io->poll_delay_us);
			budget--;
		}
	}
	status = io->read_byte(0x39, 0xf2);
	/* FIFO data may precede the bus-idle indication. Wait within the same
 * finite budget, and never turn a terminal controller error into success.
 */
	while ((status & 0x10) && !(status & 0x68) && budget) {
		io->sleep_us(io->poll_delay_us);
		budget--;
		status = io->read_byte(0x39, 0xf2);
	}
	if (!header[3] && !(status & 0x78))
		return 0;
	if ((status & 0x20) && !(status & 0x40)) {
		io->send_cp(1);
		io->encryption(0);
	} else {
		io->write_byte(0x39, 0xf3, 0x0f);
		io->write_byte(0x39, 0xf3, 0x0a);
		io->write_byte(0x39, 0xec, 0);
	}
	return -1;
}

/* Retain the SDK write/header/FIFO/recovery order, including recovery after
 * success. Latch terminal errors across status samples and require bus idle.
 * The write API leaves the caller's length unchanged.
 */
static int cnc_hdmi_ddc_write(const struct cnc_hdmi_ddc_io *io,
			     unsigned char *header, const unsigned char *data)
{
	unsigned int budget, index;
	unsigned char status, terminal = 0;

	if (!header || header[4] || (header[3] && !data))
		return -1;
	if (!header[3])
		return 0;
	budget = header[3];
	io->write_byte(0x39, 0xf3, 0x09);
	io->write_block(0x39, 0xed, 5, header);
	io->write_block(0x39, 0xf3, 1, header + 6);
	for (index = 0; index < header[3]; index++)
		io->write_block(0x39, 0xf4, 1, (unsigned char *)data + index);
	io->write_byte(0x39, 0xf3, 6);
	do {
		io->sleep_us(io->poll_delay_us);
		budget--;
		status = io->read_byte(0x39, 0xf2);
		terminal |= status & 0x68;
	} while ((status & 0x10) && budget);
	status = io->read_byte(0x39, 0xf2);
	terminal |= status & 0x68;
	if ((terminal & 0x20) && !(terminal & 0x40)) {
		io->send_cp(1);
		io->encryption(0);
	} else {
		io->write_byte(0x39, 0xf3, 0x0f);
		io->write_byte(0x39, 0xf3, 0x0a);
		io->write_byte(0x39, 0xec, 0);
		io->sleep_us(io->poll_delay_us);
	}
	return terminal || (status & 0x10) ? -1 : 0;
}

/* Repeater KSV streams may exceed the byte-sized block-read API. Keep the
 * complete 16-bit transaction length, then drain the transmitter FIFO in
 * bounded chunks. A full FIFO is readable; NOACK and a stuck bus are errors.
 */
static int cnc_hdmi_ddc_fifo_begin(const struct cnc_hdmi_ddc_io *io,
		unsigned char *header, unsigned char address, unsigned int length)
{
	if (!header || length > 0xffff)
		return -1;
	if (!length)
		return 0;
	io->write_byte(0x39, 0xf3, 0x0f);
	io->write_byte(0x39, 0xf3, 0x09);
	header[0] = 0x74; header[1] = 0; header[2] = address;
	header[3] = length; header[4] = length >> 8;
	header[5] = 0; header[6] = 2;
	io->write_block(0x39, 0xed, 5, header);
	io->write_block(0x39, 0xf3, 1, header + 6);
	return 0;
}

static int cnc_hdmi_ddc_fifo_take(const struct cnc_hdmi_ddc_io *io,
		unsigned char length, unsigned char *data)
{
	unsigned int budget = (unsigned int)length * 2, index;
	unsigned char status;

	if (length && !data)
		return -1;
	if (!length)
		return 0;
	for (;;) {
		status = io->read_byte(0x39, 0xf2);
		if (status & 0x60)
			break;
		if (io->read_byte(0x39, 0xf5) >= length) {
			for (index = 0; index < length; index++)
				io->read_block(0x39, 0xf4, 1, data + index);
			status = io->read_byte(0x39, 0xf2);
			if (!(status & 0x60))
				return 0;
			break;
		}
		if (!budget)
			break;
		budget--;
		io->sleep_us(1000);
	}
	if ((status & 0x20) && !(status & 0x40)) {
		io->send_cp(1);
		io->encryption(0);
	} else {
		io->write_byte(0x39, 0xf3, 0x0f);
		io->write_byte(0x39, 0xf3, 0x0a);
		io->write_byte(0x39, 0xec, 0);
	}
	return -1;
}

/* A complete repeater stream also needs a bounded bus-idle check. Individual
 * chunks may legitimately be read while the remaining stream is in progress.
 * This is a software bound, not a measured board timing guarantee.
 */
static int cnc_hdmi_ddc_fifo_finish(const struct cnc_hdmi_ddc_io *io)
{
	unsigned int polls;
	unsigned char status = 0;
	for (polls = 0; polls < 1000; polls++) {
		status = io->read_byte(0x39, 0xf2);
		if (status & 0x60)
			break;
		if (!(status & 0x10))
			return 0;
		if (polls != 999)
			io->sleep_us(1000);
	}
	if ((status & 0x20) && !(status & 0x40)) {
		io->send_cp(1);
		io->encryption(0);
	} else {
		io->write_byte(0x39, 0xf3, 0x0f);
		io->write_byte(0x39, 0xf3, 0x0a);
		io->write_byte(0x39, 0xec, 0);
	}
	return -1;
}

#endif
