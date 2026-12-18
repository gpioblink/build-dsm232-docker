/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_GATEWAY_H
#define CNC_WIFI_GATEWAY_H
#include <stddef.h>
/* Read-only main-table IPv4 default-route snapshot. interface==NULL selects
 * across interfaces. Return 0 and an empty string for no gateway/on-link;
 * errors leave an empty output. Interrupted/unsupported dumps are errors,
 * never a partial route. Deferred cancellation waits for the bounded query
 * and is delivered after closing its socket. No route is modified here.
 */
int cnc_wifi_gateway(const char *interface,char *output,size_t capacity);
/* SDK ABI: callers provide at least INET_ADDRSTRLEN bytes. */
int mygateway(char *output);
#endif
