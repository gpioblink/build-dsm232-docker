// SPDX-License-Identifier: GPL-2.0-only
/* WPS credential persistence through the current supplicant protocol.
 * No SSID, credentials, completion event or successful reply is fabricated.
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wifi-control.h"
#include "wifi-station.h"
#include "wifi-wps.h"

#define NETWORK_LIMIT 4096
static const char list_header[] = "network id / ssid / bssid / flags\n";

static int number(const char *start, const char *end, int *value)
{
	unsigned int n = 0;
	if (start == end) return -1;
	for (; start < end; start++) {
		unsigned int digit = (unsigned char)*start - '0';
		if (digit > 9 || n > ((unsigned int)INT_MAX - digit) / 10) return -1;
		n = n * 10 + digit;
	}
	*value = n; return 0;
}
static int request(struct cnc_wifi_control *control, const char *command, char *reply)
{
	size_t length = CNC_WIFI_CONTROL_MAX + 1;
	return cnc_wifi_control_request(control, command, reply, &length);
}
static int okay(struct cnc_wifi_control *control, const char *command)
{
	char reply[CNC_WIFI_CONTROL_MAX + 1];
	if (request(control, command, reply)) return -1;
	if (strcmp(reply, "OK\n")) { errno = EPROTO; return -1; }
	return 0;
}
static int connected_id(struct cnc_wifi_control *control, int expected)
{
	char reply[CNC_WIFI_CONTROL_MAX + 1], *line, *end;
	int id = -1, found = 0, completed = 0;
	if (request(control, "STATUS", reply)) return -1;
	for (line = reply; *line; line = end + 1) {
		end = strchr(line, '\n');
		if (!end) { errno = EPROTO; return -1; }
		if (!strncmp(line, "id=", 3)) {
			if (found++ || number(line + 3, end, &id)) { errno = EPROTO; return -1; }
		} else if (!strncmp(line, "wpa_state=", 10)) {
			if (completed || (size_t)(end - line) != 19 || memcmp(line, "wpa_state=COMPLETED", 19)) {
				errno = ENOTCONN; return -1;
			}
			completed = 1;
		}
	}
	if (!found || !completed || id != expected) { errno = ENOTCONN; return -1; }
	return 0;
}
/* Parse a complete page before any removal. Upstream 2.12 stops before a
 * partial row and supports LIST_NETWORKS LAST_ID=<last fully returned id>.
 */
static int page(char *reply, int *ids, size_t *count, int *last, int *current)
{
	char *line, *end;
	if (strncmp(reply, list_header, sizeof(list_header) - 1)) { errno = EPROTO; return -1; }
	line = reply + sizeof(list_header) - 1;
	for (; *line; line = end + 1) {
		char *ssid, *bssid, *flags, *cursor;
		int id, is_current = 0;
		end = strchr(line, '\n');
		if (!end) { errno = EPROTO; return -1; }
		*end = 0;
		ssid = strchr(line, '\t');
		bssid = ssid ? strchr(ssid + 1, '\t') : NULL;
		flags = bssid ? strchr(bssid + 1, '\t') : NULL;
		if (!flags || bssid + 1 == flags || strchr(flags + 1, '\t') || number(line, ssid, &id) || id <= *last) {
			errno = EPROTO; return -1;
		}
		for (cursor = flags + 1; *cursor;) {
			char *close;
			if (*cursor != '[' || !(close = strchr(cursor, ']'))) { errno = EPROTO; return -1; }
			if (close - cursor == 8 && !memcmp(cursor, "[CURRENT]", 9)) {
				if (is_current++) { errno = EPROTO; return -1; }
			}
			cursor = close + 1;
		}
		if (*count == NETWORK_LIMIT) { errno = E2BIG; return -1; }
		ids[(*count)++] = id; *last = id;
		if (is_current) {
			if (*current >= 0) { errno = EPROTO; return -1; }
			*current = id;
		}
	}
	return 0;
}
int cnc_wifi_save_wps(struct cnc_wifi_control *control, const char *active, const char *saved)
{
	char reply[CNC_WIFI_CONTROL_MAX + 1], command[64];
	int *ids, last = -1, current = -1, ret = -1, saved_errno;
	size_t count = 0;
	if (!control || !active || !*active || !saved || !*saved || !strcmp(active, saved)) {
		errno = EINVAL; return -1;
	}
	ids = malloc(NETWORK_LIMIT * sizeof(*ids));
	if (!ids) return -1;
	for (;;) {
		size_t before = count;
		snprintf(command, sizeof(command), "LIST_NETWORKS LAST_ID=%d", last);
		if (request(control, command, reply) || page(reply, ids, &count, &last, &current)) goto out;
		if (before == count) break;
	}
	if (current < 0 || connected_id(control, current)) { if (current < 0) errno = ENOTCONN; goto out; }
	for (size_t i = 0; i < count; i++) {
		if (ids[i] == current) continue;
		if (connected_id(control, current)) goto out;
		snprintf(command, sizeof(command), "REMOVE_NETWORK %d", ids[i]);
		if (okay(control, command)) goto out;
	}
	if (connected_id(control, current) || okay(control, "SAVE_CONFIG")) goto out;
	ret = cnc_wifi_restore_station_config(active, saved);
out:
	saved_errno = errno; free(ids); errno = saved_errno; return ret;
}
