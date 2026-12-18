/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CNC1800L_VIDEO_H
#define _LINUX_CNC1800L_VIDEO_H

/* Success holds the video lifecycle mutex until end. All exported register
 * operations and host-interface dereferences require this transaction.
 * Lock order: display feeder control -> video lifecycle -> shared clocks.
 */
int cnc1800l_video_transaction_begin(void);
void cnc1800l_video_transaction_end(void);
unsigned int __video_read(unsigned int address);
unsigned int __video_write(unsigned int value, unsigned int address);

#endif
