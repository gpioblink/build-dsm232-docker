/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_HDMI_VIC_H
#define CNC_HDMI_VIC_H
/* CEA entries follow VModeTables[].ModeId.Mode_C1. PC/custom entries have
 * no CEA VIC and are zero-filled. Shared with the SDK userspace data shim.
 */
#define CNC_HDMI_VIC_COUNT 100
#define CNC_HDMI_VIC_VALUES { \
 1, 2, 4, 5, 6, 8, 8, 10, 12, 12, 14, 16, 17, 19, 20, 21, \
 23, 23, 23, 25, 27, 27, 27, 29, 31, 32, 33, 34, 35, 37, 39, \
 40, 41, 42, 44, 46, 47, 48, 50, 52, 54, 56, 58 }
/* Initial aspect for a valid public HDMI ID, independently checked against
 * the native TVOUT boot map. Runtime HDMISetVideo supplies its own aspect.
 */
static inline unsigned int cnc_hdmi_initial_aspect(unsigned int timing)
{
	if (timing >= 20 && timing <= 22) return 2; /* HDMI_ASPECT_NONE */
	switch (timing) {
	case 1: case 2: case 4: case 6: case 8: case 17: case 18:
		return 0;
	default:
		return 1;
	}
}
#endif
