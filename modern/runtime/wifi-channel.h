/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_CHANNEL_H
#define CNC_WIFI_CHANNEL_H
struct cnc_wifi_channel_result {
	unsigned int channel, fresh_bss;
	int scan_completed, scan_error;
};
/* Caller owns this down STA/AP interface; no concurrent network manager.
 * Success requires restoring flags/type. Fallback is explicit in scan_error and
 * is selected only from kernel-reported channels allowing a 20 MHz g-mode AP.
 */
int cnc_wifi_select_ap_channel(const char *interface, unsigned int timeout_ms,
	struct cnc_wifi_channel_result *result);
#endif
