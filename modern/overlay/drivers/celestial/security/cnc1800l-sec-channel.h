/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC1800L_SEC_CHANNEL_H
#define CNC1800L_SEC_CHANNEL_H

#include "cnc1800l-sec-core.h"

#define CNC_SEC_TOGGLE 0x80000000U
#define CNC_SEC_EVENT_IN 1U
#define CNC_SEC_EVENT_OUT 2U
#define CNC_SEC_EVENT_END 4U

/* Plain state, independent of the SDK's obsolete kernel structure layouts. */
struct cnc_sec_ring {
	u32 base, size, write, read;
};
struct cnc_sec_channel {
	struct cnc_sec_ring input, output;
	u32 stream;
};

int cnc_sec_channel_init(struct cnc_sec_io *io, unsigned int id,
			 struct cnc_sec_channel *channel);
int cnc_sec_channel_start(struct cnc_sec_io *io, unsigned int id);
int cnc_sec_channel_stop(struct cnc_sec_io *io, unsigned int id);
int cnc_sec_channel_flush(struct cnc_sec_io *io, unsigned int id);
int cnc_sec_channel_done(struct cnc_sec_io *io, unsigned int id, u32 *done);
int cnc_sec_channel_input_free(struct cnc_sec_io *io, unsigned int id,
			       struct cnc_sec_channel *channel, u32 *bytes);
int cnc_sec_channel_output_size(struct cnc_sec_io *io, unsigned int id,
				struct cnc_sec_channel *channel, u32 *bytes);
int cnc_sec_channel_input_write(struct cnc_sec_io *io, unsigned int id,
				struct cnc_sec_channel *channel, u32 pointer);
int cnc_sec_channel_output_read(struct cnc_sec_io *io, unsigned int id,
				struct cnc_sec_channel *channel, u32 pointer);
int cnc_sec_channel_notify(struct cnc_sec_io *io, unsigned int id, bool stream,
			   unsigned int event, bool enable);
int cnc_sec_channel_threshold(struct cnc_sec_io *io, unsigned int id,
			      bool stream, u32 threshold);
u32 cnc_sec_channel_irq(struct cnc_sec_io *io, u32 events[CNC_SEC_CHANNELS]);
int cnc_sec_ring_used(const struct cnc_sec_ring *ring, u32 *bytes);
int cnc_sec_ring_advance(const struct cnc_sec_ring *ring, u32 pointer,
			 u32 bytes, u32 *next);

#endif
