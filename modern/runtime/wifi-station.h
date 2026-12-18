/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_STATION_H
#define CNC_WIFI_STATION_H
int cnc_wifi_run_program(char *const arguments[], unsigned int timeout_ms);
int cnc_wifi_ensure_station_config(const char *path);
int cnc_wifi_restore_station_config(const char *source, const char *destination);
int cnc_wifi_start_station(const char *binary, const char *interface,
			   const char *configuration, const char *pidfile);
#endif
