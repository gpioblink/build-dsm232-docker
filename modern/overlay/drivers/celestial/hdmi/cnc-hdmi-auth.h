/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_HDMI_AUTH_H
#define CNC_HDMI_AUTH_H
/* Conservative software bound, not a measured transmitter readiness time. */
#define CNC_HDCP_RI_POLLS 1000
#define CNC_HDCP_RI_DELAY_US 1000
#define CNC_HDCP_KSV_CACHE_BYTES 155
#define CNC_HDCP_SDK_PART2_NOW_OFFSET 4
#define CNC_HDCP_SDK_PART2_START_OFFSET 12
/* SDK timeval arithmetic retains its signed microsecond truncation. Check
 * direction/range before subtraction and saturate before the 16-bit ABI.
 */
static inline unsigned int cnc_hdmi_part2_timeval(int start_sec, int start_us, int now_sec, int now_us)
{
	unsigned int seconds;
	int milliseconds;
	if (start_us < 0 || start_us >= 1000000 || now_us < 0 || now_us >= 1000000 ||
	    now_sec < start_sec || (now_sec == start_sec && now_us < start_us))
		return 5001;
	seconds = (unsigned int)now_sec - (unsigned int)start_sec;
	if (seconds > 6) return 5001;
	milliseconds = seconds * 1000 + (now_us - start_us) / 1000;
	return milliseconds > 5000 ? 5001 : milliseconds;
}
struct cnc_hdmi_ri_ops {
	void (*read_rx)(unsigned char, unsigned char, unsigned char *);
	void (*read_block)(unsigned char, unsigned char, unsigned char, unsigned char *);
	void (*send_cp)(unsigned char);
	void (*encryption)(unsigned char);
	void (*interrupts)(unsigned char);
	const unsigned char *error;
};
struct cnc_hdmi_sha_ops {
	void (*read_rx)(unsigned char, unsigned char, unsigned char *);
	void (*begin)(unsigned char, unsigned short);
	void (*take)(unsigned char, unsigned char *);
	void (*finish)(void);
	unsigned char (*hpd)(void);
	void (*send_cp)(unsigned char);
	void (*encryption)(unsigned char);
	void (*interrupts)(unsigned char);
	unsigned char *error;
	const unsigned char *state;
	const unsigned char *mx;
	unsigned char *cache;
};
struct cnc_hdmi_repeater_ops {
	void (*read_rx)(unsigned char, unsigned char, unsigned char *);
	void (*send_cp)(unsigned char);
	void (*encryption)(unsigned char);
	void (*interrupts)(unsigned char);
	unsigned char *state, *asserted, *error;
	unsigned short *timeout;
	const unsigned char *bksv, *cache;
};
#endif
