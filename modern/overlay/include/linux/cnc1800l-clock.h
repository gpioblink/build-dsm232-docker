/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CNC1800L_CLOCK_H
#define _LINUX_CNC1800L_CLOCK_H

#include <linux/types.h>

/* Output 0/1 and SDK DISP_CLOCK_MODE index. Check rejects missing SDK PLL
 * coefficients without touching hardware. Programming may sleep and stops
 * on the first register error; it does not roll back partial hardware writes.
 * hdmi selects the SDK's additional 1x TMDS sequence under the same mutex.
 */
int cnc1800l_display_clock_check(unsigned int output, unsigned int mode);
int cnc1800l_display_setclock(unsigned int output, unsigned int mode, bool hdmi);

/* Logical TVE output 0 drives TMDS/reset and optionally DAC1; output 1
 * optionally powers DAC0. analog selects the board's existing DAC path.
 * Preserve the SDK enable/reset delays, stop on the first error, and share
 * the complete transaction lock with display PLL/TMDS programming.
 * Partial hardware writes are not rolled back; a retry repeats the sequence.
 */
int cnc1800l_tve_enable(unsigned int output, bool enable, bool analog);
/* Physical DAC index 0/1, for the first-mode setup before DF publication. */
int cnc1800l_dac_power(unsigned int dac, bool enable);

/* SDK AUDIO_CLOCK_MODE index, not a frequency in Hz. Safe in hard IRQ and
 * with interrupts disabled; returns a register or argument error to callers.
 */
int cnc1800l_audio_setclock(unsigned int mode);

#endif
