/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_HDMI_DVI_H
#define CNC_HDMI_DVI_H

#define CNC_HDMI_INPUT_TYPES 7
struct cnc_hdmi_dvi_ops {
	void (*reset)(void);
	unsigned char (*write_byte)(unsigned char, unsigned char, unsigned char);
	void (*hdmi_mode)(unsigned char);
	void (*wake)(unsigned char);
	void (*soft_reset)(void);
	void (*de_config)(void);
	void (*video_path)(void);
	unsigned char (*tmds_setup)(unsigned char);
	void (*interrupts)(void);
	int (*sleep_us)(unsigned int);
};

#endif
