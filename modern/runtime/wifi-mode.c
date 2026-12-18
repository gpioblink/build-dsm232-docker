// SPDX-License-Identifier: GPL-2.0-only
/* The shipped AR6003 fw-3.bin exposes one ath6kl virtual interface.
 * Preserve the SDK's STA/AP names by renaming it while down. Never claim
 * concurrent STA/AP or change the firmware's advertised interface count.
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include "wifi-mode.h"

/* All daemons started by this manager use these PID files. Do not rename
 * the interface while a previous supplicant/AP daemon still owns it.
 */
static int cnc_wifi_stop(const char *name)
{
	char path[96], text[96], *end;
	long value;
	FILE *file;
	int attempt;
	pid_t pid;

	snprintf(path, sizeof(path), "/var/run/%s.pid", name);
	file = fopen(path, "r");
	if (!file)
		return errno == ENOENT ? 0 : -1;
	if (!fgets(text, sizeof(text), file)) {
		fclose(file);
		errno = EINVAL;
		return -1;
	}
	fclose(file);
	errno = 0;
	value = strtol(text, &end, 10);
	while (isspace((unsigned char)*end))
		end++;
	if (errno || *end || value <= 1 || value > INT_MAX) {
		errno = EINVAL;
		return -1;
	}
	pid = value;
	/* Refuse a stale PID reused by an unrelated process. */
	snprintf(path, sizeof(path), "/proc/%ld/comm", value);
	file = fopen(path, "r");
	if (!file) {
		if (errno == ENOENT)
			return 0;
		return -1;
	}
	end = fgets(text, sizeof(text), file);
	fclose(file);
	if (!end) {
		errno = EIO;
		return -1;
	}
	text[strcspn(text, "\n")] = 0;
	if (strcmp(text, name)) {
		errno = ESTALE;
		return -1;
	}
	if (kill(pid, SIGTERM) && errno != ESRCH)
		return -1;
	for (attempt = 0; attempt < 30; attempt++) {
		if (kill(pid, 0)) {
			if (errno == ESRCH)
				return 0;
			return -1;
		}
		usleep(100000);
	}
	errno = EBUSY;
	return -1;
}

int cnc_wifi_stop_ap(void)
{
	int first = 0;
	if (cnc_wifi_stop("hostapd")) first = errno;
	if (cnc_wifi_stop("udhcpd") && !first) first = errno;
	if (first) { errno = first; return -1; }
	return 0;
}

int cnc_wifi_stop_dhcp(void)
{
	return cnc_wifi_stop("udhcpc");
}

int cnc_wifi_select_mode(int ap)
{
	static const char *const daemons[] = {
		"wpa_supplicant", "hostapd", "udhcpc", "udhcpd"
	};
	const char *target = ap ? "wlan1" : "wlan0";
	const char *other = ap ? "wlan0" : "wlan1";
	struct ifreq request = {0};
	unsigned int index, other_index, i;
	int fd, ret = -1, saved_errno;

	for (i = 0; i < sizeof(daemons) / sizeof(daemons[0]); i++) {
		if (cnc_wifi_stop(daemons[i])) {
			fprintf(stderr, "Cannot stop %s before Wi-Fi mode change: %s\n",
				daemons[i], strerror(errno));
			return -1;
		}
	}
	index = if_nametoindex(target);
	other_index = if_nametoindex(other);
	if ((!index && !other_index) || (index && other_index)) {
		errno = index ? EEXIST : ENODEV;
		return -1;
	}
	fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return -1;
	strcpy(request.ifr_name, index ? target : other);
	if (ioctl(fd, SIOCGIFFLAGS, &request))
		goto out;
	request.ifr_flags &= ~IFF_UP;
	if (ioctl(fd, SIOCSIFFLAGS, &request))
		goto out;
	if (!index) {
		strcpy(request.ifr_newname, target);
		if (ioctl(fd, SIOCSIFNAME, &request))
			goto out;
	}
	ret = 0;
out:
	saved_errno = errno;
	close(fd);
	errno = saved_errno;
	return ret;
}
