/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_WPS_H
#define CNC_WIFI_WPS_H
struct cnc_wifi_control;
/* Keep the verified connected network, save through the real supplicant,
 * then atomically copy its active configuration to the saved file.
 * The caller serializes configuration restoration against this operation.
 */
int cnc_wifi_save_wps(struct cnc_wifi_control *control,
	const char *active, const char *saved);
#endif
