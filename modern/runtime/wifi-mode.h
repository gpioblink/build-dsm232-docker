/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_MODE_H
#define CNC_WIFI_MODE_H
int cnc_wifi_stop_ap(void);
int cnc_wifi_stop_dhcp(void);
int cnc_wifi_select_mode(int ap);
#endif
