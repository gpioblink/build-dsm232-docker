// SPDX-License-Identifier: GPL-2.0-only
/* Register/ring protocol recovered from the original GPL cncsec.ko.
 * Valid register transactions are differential-tested against its ARM code.
 * Reject malformed DMA pointers instead of copying outside the carveout.
 */
#include "cnc1800l-sec-channel.h"

static u32 read_reg(struct cnc_sec_io *io, u32 offset)
{
	return io->read(io->context, CNC_SEC_CRYPTO, offset);
}

static void write_reg(struct cnc_sec_io *io, u32 offset, u32 value)
{
	io->write(io->context, CNC_SEC_CRYPTO, offset, value);
}

static u32 flush_reg(unsigned int id)
{
	return id ? id * 0x100 + 0x20 : 0x24;
}

static bool valid_pointer(const struct cnc_sec_ring *ring, u32 pointer)
{
	u32 address = pointer & ~CNC_SEC_TOGGLE;

	return ring->size && ring->base < CNC_SEC_TOGGLE &&
		ring->size <= CNC_SEC_TOGGLE - ring->base &&
		address >= ring->base && address - ring->base < ring->size;
}

int cnc_sec_ring_used(const struct cnc_sec_ring *ring, u32 *bytes)
{
	u32 write = ring->write & ~CNC_SEC_TOGGLE;
	u32 read = ring->read & ~CNC_SEC_TOGGLE;
	u32 used;

	if (!bytes || !valid_pointer(ring, ring->write) ||
	    !valid_pointer(ring, ring->read))
		return -3;
	used = write - read;
	if ((ring->write ^ ring->read) & CNC_SEC_TOGGLE)
		used += ring->size;
	if (used > ring->size)
		return -3;
	*bytes = used;
	return 0;
}

int cnc_sec_ring_advance(const struct cnc_sec_ring *ring, u32 pointer,
			 u32 bytes, u32 *next)
{
	u32 offset, toggle = pointer & CNC_SEC_TOGGLE;

	if (!next || !valid_pointer(ring, pointer) || bytes > ring->size)
		return -3;
	offset = (pointer & ~CNC_SEC_TOGGLE) - ring->base + bytes;
	if (offset >= ring->size) {
		offset -= ring->size;
		toggle ^= CNC_SEC_TOGGLE;
	}
	*next = (ring->base + offset) | toggle;
	return 0;
}

int cnc_sec_channel_init(struct cnc_sec_io *io, unsigned int id,
			 struct cnc_sec_channel *channel)
{
	u32 base = id * 0x100, unused;

	if (id >= CNC_SEC_CHANNELS || !channel || channel->stream > 1 ||
	    cnc_sec_ring_used(&channel->input, &unused) ||
	    cnc_sec_ring_used(&channel->output, &unused))
		return -3;
	if (!channel->stream) {
		/* These two block registers are global, including in the SDK. */
		write_reg(io, 0x64, channel->input.base);
		write_reg(io, 0x68, channel->output.base);
	} else {
		write_reg(io, base + 0x68, channel->input.base);
		write_reg(io, base + 0x64, channel->input.base + channel->input.size);
		write_reg(io, base + 0x6c, channel->input.write);
		write_reg(io, base + 0x70, channel->input.read);
		write_reg(io, base + 0x78, channel->output.base);
		write_reg(io, base + 0x74, channel->output.base + channel->output.size);
		write_reg(io, base + 0x7c, channel->output.write);
		write_reg(io, base + 0x80, channel->output.read);
	}
	write_reg(io, flush_reg(id), 0);
	return 0;
}

int cnc_sec_channel_start(struct cnc_sec_io *io, unsigned int id)
{
	u32 mode;

	if (id >= CNC_SEC_CHANNELS)
		return -3;
	write_reg(io, flush_reg(id), 0);
	mode = read_reg(io, id * 0x100 + 0x28);
	write_reg(io, id * 0x100 + 0x28, mode | 0x80000000U);
	return 0;
}

int cnc_sec_channel_stop(struct cnc_sec_io *io, unsigned int id)
{
	u32 mode;

	if (id >= CNC_SEC_CHANNELS)
		return -3;
	mode = read_reg(io, id * 0x100 + 0x28);
	write_reg(io, id * 0x100 + 0x28, mode & ~0x80000000U);
	write_reg(io, flush_reg(id), 0);
	return 0;
}

/* Caller inserts the SDK's 0xbeefbeef marker for 64-byte-aligned input
 * before this register write; it must first wait for four free bytes.
 */
int cnc_sec_channel_flush(struct cnc_sec_io *io, unsigned int id)
{
	if (id >= CNC_SEC_CHANNELS)
		return -3;
	write_reg(io, flush_reg(id), 1);
	return 0;
}

int cnc_sec_channel_done(struct cnc_sec_io *io, unsigned int id, u32 *done)
{
	u32 active, bit;

	if (id >= CNC_SEC_CHANNELS || !done)
		return -3;
	active = read_reg(io, 12);
	read_reg(io, 0);
	bit = id ? 1U << (id * 4 + 2) : 1U;
	*done = !(active & bit);
	if (id && !*done) {
		write_reg(io, id * 0x100 + 0x20, 0);
		write_reg(io, 12, active & ~bit);
	}
	/* The native ioctl frontend supplies the SDK's msleep(5). */
	return 0;
}

int cnc_sec_channel_input_free(struct cnc_sec_io *io, unsigned int id,
			       struct cnc_sec_channel *channel, u32 *bytes)
{
	u32 used;

	if (id >= CNC_SEC_CHANNELS || !channel || !bytes)
		return -3;
	if (!channel->stream) {
		*bytes = channel->input.size;
		return 0;
	}
	channel->input.read = read_reg(io, id * 0x100 + 0x70);
	if (cnc_sec_ring_used(&channel->input, &used))
		return -3;
	*bytes = channel->input.size - used;
	return 0;
}

int cnc_sec_channel_output_size(struct cnc_sec_io *io, unsigned int id,
				struct cnc_sec_channel *channel, u32 *bytes)
{
	if (id >= CNC_SEC_CHANNELS || !channel || !bytes || !channel->stream)
		return -3;
	channel->output.write = read_reg(io, id * 0x100 + 0x7c);
	return cnc_sec_ring_used(&channel->output, bytes);
}

int cnc_sec_channel_input_write(struct cnc_sec_io *io, unsigned int id,
				struct cnc_sec_channel *channel, u32 pointer)
{
	if (id >= CNC_SEC_CHANNELS || !channel || !channel->stream ||
	    !valid_pointer(&channel->input, pointer))
		return -3;
	channel->input.write = pointer;
	write_reg(io, id * 0x100 + 0x6c, pointer);
	return 0;
}

int cnc_sec_channel_output_read(struct cnc_sec_io *io, unsigned int id,
				struct cnc_sec_channel *channel, u32 pointer)
{
	if (id >= CNC_SEC_CHANNELS || !channel || !channel->stream ||
	    !valid_pointer(&channel->output, pointer))
		return -3;
	channel->output.read = pointer;
	write_reg(io, id * 0x100 + 0x80, pointer);
	return 0;
}

int cnc_sec_channel_notify(struct cnc_sec_io *io, unsigned int id, bool stream,
			   unsigned int event, bool enable)
{
	u32 bit, mask;

	if (id >= CNC_SEC_CHANNELS || event > 2)
		return -3;
	if (event < 2 && !stream)
		return 0;
	bit = (event == 2 && !id) ? 0 : id * 4 + event;
	mask = 1U << bit;
	bit = read_reg(io, 4);
	/* Correct the SDK disable-END channel mix-up: disable the bit that
	 * enable-END selected, instead of disabling another channel's bit.
	 */
	write_reg(io, 4, enable ? bit | mask : bit & ~mask);
	return 0;
}

int cnc_sec_channel_threshold(struct cnc_sec_io *io, unsigned int id,
			      bool stream, u32 threshold)
{
	if (id >= CNC_SEC_CHANNELS)
		return -3;
	/* Both original threshold operations address this register. */
	if (stream)
		write_reg(io, id * 0x100 + 0x84, threshold);
	return 0;
}

u32 cnc_sec_channel_irq(struct cnc_sec_io *io, u32 events[CNC_SEC_CHANNELS])
{
	u32 status = read_reg(io, 0), enabled = read_reg(io, 4);
	u32 ack = read_reg(io, 8);
	unsigned int id;

	/* Channel 0 shares the input/completion bit. Preserve the SDK's input
	 * event and also report completion so finish pollers can wake up.
	 */
	events[0] = (status & 1) ? CNC_SEC_EVENT_IN | CNC_SEC_EVENT_END : 0;
	for (id = 1; id < CNC_SEC_CHANNELS; id++)
		events[id] = (status >> (id * 4)) & 7;
	write_reg(io, 4, enabled & ~status);
	write_reg(io, 8, ack & ~status);
	return status;
}
