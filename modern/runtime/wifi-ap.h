/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_AP_H
#define CNC_WIFI_AP_H
int cnc_wifi_prepare_ap_config(const char *configuration, const char *interface,
	const char *mac_file, unsigned int channel);
int cnc_wifi_start_hostapd(const char *binary, const char *configuration, const char *pidfile);
/* Check hostapd's reported per-interface state, not radio/client operation. */
int cnc_wifi_ap_wait_enabled(const char *endpoint, unsigned int timeout_ms);
#endif
