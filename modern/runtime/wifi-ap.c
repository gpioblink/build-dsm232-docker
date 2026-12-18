// SPDX-License-Identifier: GPL-2.0-only
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "wifi-ap.h"
#include "wifi-control.h"
#include "wifi-station.h"

static int ap_mac(const char *path, char *suffix)
{
	unsigned char bytes[6];
	char text[21];
	size_t size = 0;
	struct stat status;
	int fd, ret = -1, saved_errno;
	fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC); if (fd < 0) return -1;
	if (fstat(fd, &status)) goto out;
	if (!S_ISREG(status.st_mode)) { errno = EINVAL; goto out; }
	while (size < sizeof(text)) {
		ssize_t n = read(fd, text + size, sizeof(text) - size);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) goto out;
		if (!n) break;
		size += n;
	}
	if (size && text[size - 1] == '\n') size--;
	if (size && text[size - 1] == '\r') size--;
	if (size != 17) { errno = EINVAL; goto out; }
	for (size_t i = 0; i < 6; i++) {
		char pair[3] = {text[3*i], text[3*i+1], 0};
		if (!isxdigit((unsigned char)pair[0]) || !isxdigit((unsigned char)pair[1]) ||
		    (i < 5 && text[3*i+2] != ':')) { errno = EINVAL; goto out; }
		bytes[i] = strtoul(pair, NULL, 16);
	}
	if ((bytes[0] & 1) || !(bytes[0] | bytes[1] | bytes[2] | bytes[3] | bytes[4] | bytes[5])) {
		errno = EINVAL; goto out;
	}
	snprintf(suffix, 5, "%02X%02X", bytes[4], bytes[5]); ret = 0;
out:
	saved_errno = errno;
	if (close(fd) && !ret) return -1;
	errno = saved_errno; return ret;
}
int cnc_wifi_prepare_ap_config(const char *configuration, const char *interface,
	const char *mac_file, unsigned int channel)
{
	char suffix[5], text[1024], *temporary;
	int fd, size, ret = -1, saved_errno;
	size_t done = 0;
	if (!configuration || !*configuration || !interface || !*interface || !mac_file ||
	    strlen(interface) >= IFNAMSIZ || strspn(interface, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") != strlen(interface) ||
	    channel < 1 || channel > 13) { errno = EINVAL; return -1; }
	if (ap_mac(mac_file, suffix)) return -1;
	size = snprintf(text, sizeof(text),
		"ctrl_interface=/var/run/hostapd\ninterface=%s\ndriver=nl80211\nssid=G-cluster_%s\n"
		"ignore_broadcast_ssid=0\nlogger_syslog=-1\nlogger_syslog_level=2\nlogger_stdout=-1\n"
		"logger_stdout_level=2\nhw_mode=g\nchannel=%u\nbeacon_int=100\ndtim_period=2\n"
		"max_num_sta=5\nwmm_enabled=1\n", interface, suffix, channel);
	if (size < 0 || (size_t)size >= sizeof(text)) { errno = EOVERFLOW; return -1; }
	temporary = malloc(strlen(configuration) + sizeof(".XXXXXX")); if (!temporary) return -1;
	sprintf(temporary, "%s.XXXXXX", configuration);
	fd = mkstemp(temporary); if (fd < 0) goto free_name;
	while (done < (size_t)size) {
		ssize_t n = write(fd, text + done, size - done);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) { if (!n) errno = EIO; goto close_file; }
		done += n;
	}
	if (fsync(fd)) goto close_file;
	if (close(fd)) goto unlink_file;
	ret = rename(temporary, configuration); goto unlink_file;
close_file:
	saved_errno = errno; close(fd); errno = saved_errno;
unlink_file:
	saved_errno = errno; unlink(temporary); errno = saved_errno;
free_name:
	free(temporary); return ret;
}
int cnc_wifi_start_hostapd(const char *binary, const char *configuration, const char *pidfile)
{
	if (!binary || !*binary || !configuration || !*configuration || !pidfile || !*pidfile) { errno = EINVAL; return -1; }
	char *const arguments[] = {(char *)binary, "-t", (char *)configuration, "-B", "-P", (char *)pidfile, NULL};
	return cnc_wifi_run_program(arguments, 30000);
}
static void ap_event(unsigned char *data, size_t length, void *unused)
{ (void)data; (void)length; (void)unused; }
static int ap_state(const char *reply)
{
	static const char *const pending[] = {"UNINITIALIZED", "COUNTRY_UPDATE", "ACS", "HT_SCAN", "DFS"};
	const char *line = reply;
	int found = 0, result = -1;
	while (*line) {
		const char *end = strchr(line, '\n');
		if (!end) { errno = EPROTO; return -1; }
		if (!strncmp(line, "state=", 6)) {
			size_t length = end - line - 6;
			const char *value = line + 6;
			if (found++) { errno = EPROTO; return -1; }
			if (length == 7 && !memcmp(value, "ENABLED", 7)) result = 1;
			else {
				for (size_t i = 0; i < sizeof(pending)/sizeof(*pending); i++)
					if (strlen(pending[i]) == length && !memcmp(value, pending[i], length)) result = 0;
				if (result < 0) { errno = EHOSTDOWN; return -1; }
			}
		}
		line = end + 1;
	}
	if (!found) errno = EPROTO;
	return result;
}
int cnc_wifi_ap_wait_enabled(const char *endpoint, unsigned int timeout_ms)
{
	struct cnc_wifi_control *control = NULL;
	struct timespec start, now, pause = {0, 100000000};
	char reply[CNC_WIFI_CONTROL_MAX + 1];
	int ret = -1, saved_errno;
	if (!timeout_ms || timeout_ms > 30000 || !endpoint || !*endpoint) { errno = EINVAL; return -1; }
	if (clock_gettime(CLOCK_MONOTONIC, &start)) return -1;
	if (cnc_wifi_control_open(&control, endpoint, timeout_ms, ap_event, NULL)) return -1;
	for (;;) {
		size_t length = sizeof(reply);
		int state;
		if (clock_gettime(CLOCK_MONOTONIC, &now)) break;
		if ((now.tv_sec - start.tv_sec)*1000LL + (now.tv_nsec - start.tv_nsec)/1000000 >= timeout_ms) { errno = ETIMEDOUT; break; }
		if (cnc_wifi_control_request(control, "STATUS", reply, &length)) break;
		state = ap_state(reply);
		if (state < 0) break;
		if (state) { ret = 0; break; }
		nanosleep(&pause, NULL);
	}
	saved_errno = errno; cnc_wifi_control_destroy(control); errno = saved_errno; return ret;
}
