/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_DHCP_H
#define CNC_WIFI_DHCP_H
/* Start with a private, single-use completion file. execute and stop are the
 * manager's bounded command transport and owned DHCP PID cleanup. Success
 * requires a checked bound/renew hook and matching applied IPv4 state; client
 * exit zero alone is insufficient. The caller stops the previous client first.
 * The startup file is retired after the call; renewals still configure/verify
 * the network but cannot recreate or complete a later startup generation.
 */
int cnc_wifi_dhcp_start(const char *interface,unsigned int retries,
 int (*execute)(char *command),int (*stop)(void));
/* CLI event operations: check, dns, server, commit, fail, deconfig, leasefail.
 * Uses udhcpc's environment; commit receives bound or renew as its event.
 */
int cnc_wifi_dhcp_event(const char *operation,const char *event);
#endif
