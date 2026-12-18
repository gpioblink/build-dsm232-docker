/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_PING_H
#define CNC_WIFI_PING_H
#include <stdint.h>
struct cnc_wifi_ping;
struct cnc_wifi_ping_result {unsigned int sent,ignored;uint64_t elapsed_us;};
struct cnc_wifi_ping_stats {
 uint64_t probes,sent,replies,failures,cancelled,ignored;
 int last_error;
};
/* One bounded, fresh 64-byte IPv4 ICMP echo. interface may be NULL. A reply
 * must match source, ID, sequence, payload and IPv4/ICMP checksums. Return 0
 * only for a matching reply; timeout/resource errors set errno. Cancellation
 * is deferred until its socket is closed. No automatic send retry.
 */
int cnc_wifi_ping_probe(const char *interface,const char *address,
 unsigned int timeout_ms,struct cnc_wifi_ping_result *result);
/* A NULL address refreshes the selected interface's default gateway on each
 * round, retaining the SDK fallback if no gateway exists. interval_ms is the
 * wait AFTER each completed round; timeout_ms covers the echo transaction.
 * This keepalive never publishes Wi-Fi/Internet/application readiness.
 */
int cnc_wifi_ping_open(struct cnc_wifi_ping **result,const char *interface,
 const char *address,unsigned int interval_ms,unsigned int timeout_ms);
int cnc_wifi_ping_stats(struct cnc_wifi_ping *control,struct cnc_wifi_ping_stats *result);
/* Stop wakes echo/interval waits and joins the owned worker. Gateway lookup
 * has its own existing bounded transaction. Stop is idempotent. The caller
 * releases all API references before destroy; neither frees another owner.
 */
int cnc_wifi_ping_stop(struct cnc_wifi_ping *control);
int cnc_wifi_ping_destroy(struct cnc_wifi_ping *control);
#endif
