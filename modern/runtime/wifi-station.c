// SPDX-License-Identifier: GPL-2.0-only
/* Prepare the SDK station template before starting the real supplicant.
 * Saved credentials are restored atomically by the adapted manager worker.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "wifi-station.h"

static const char station_template[] =
	"update_config=1\n"
	"ctrl_interface=/var/run/wpa_supplicant\n"
	"ap_scan=1\n"
	"fast_reauth=1\n\n";

static int existing_config(const char *path)
{
	struct stat status;
	int fd, ret, saved_errno;

	fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ret = fstat(fd, &status);
	if (!ret && (!S_ISREG(status.st_mode) || !status.st_size)) {
		errno = EINVAL;
		ret = -1;
	}
	saved_errno = errno;
	close(fd);
	errno = saved_errno;
	return ret;
}

int cnc_wifi_ensure_station_config(const char *path)
{
	char *temporary;
	size_t done = 0, size = sizeof(station_template) - 1;
	int fd, ret = -1, saved_errno;

	if (!path || !*path) { errno = EINVAL; return -1; }
	if (!existing_config(path))
		return 0;
	if (errno != ENOENT)
		return -1;
	temporary = malloc(strlen(path) + sizeof(".XXXXXX"));
	if (!temporary)
		return -1;
	sprintf(temporary, "%s.XXXXXX", path);
	fd = mkstemp(temporary);
	if (fd < 0)
		goto out;
	while (done < size) {
		ssize_t n = write(fd, station_template + done, size - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) { if (!n) errno = EIO; goto close_file; }
		done += n;
	}
	if (fsync(fd))
		goto close_file;
	if (close(fd))
		goto unlink_file;
	fd = -1;
	/* Publish a complete private file, without replacing an existing
	 * configuration created concurrently by another startup process.
	 */
	if (!link(temporary, path))
		ret = 0;
	else if (errno == EEXIST)
		ret = existing_config(path);
	goto unlink_file;
close_file:
	saved_errno = errno;
	close(fd);
	errno = saved_errno;
unlink_file:
	saved_errno = errno;
	unlink(temporary);
	errno = saved_errno;
out:
	free(temporary);
	return ret;
}

/* Copy saved credentials before RECONFIGURE. The saved file is read-only;
 * replace only the complete active copy, retaining it on any copy error.
 */
int cnc_wifi_restore_station_config(const char *source, const char *destination)
{
	struct stat status;
	char buffer[4096], *temporary;
	int input = -1, output = -1, ret = -1, saved_errno;
	size_t total = 0;

	if (!source || !destination || !*source || !*destination || !strcmp(source, destination)) {
		errno = EINVAL; return -1;
	}
	input = open(source, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (input < 0) return -1;
	if (fstat(input, &status)) goto close_input;
	if (!S_ISREG(status.st_mode) || !status.st_size) { errno = EINVAL; goto close_input; }
	temporary = malloc(strlen(destination) + sizeof(".XXXXXX"));
	if (!temporary) goto close_input;
	sprintf(temporary, "%s.XXXXXX", destination);
	output = mkstemp(temporary);
	if (output < 0) goto free_name;
	for (;;) {
		ssize_t length = read(input, buffer, sizeof(buffer));
		size_t done = 0;
		if (length < 0 && errno == EINTR) continue;
		if (length < 0) goto close_output;
		if (!length) break;
		if ((size_t)length > (size_t)status.st_size - total) { errno = EIO; goto close_output; }
		while (done < (size_t)length) {
			ssize_t n = write(output, buffer + done, length - done);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) { if (!n) errno = EIO; goto close_output; }
			done += n;
		}
		total += length;
	}
	if (total != (size_t)status.st_size) { errno = EIO; goto close_output; }
	if (fsync(output)) goto close_output;
	if (close(output)) { output = -1; goto close_output; }
	output = -1;
	if (close(input)) { input = -1; goto close_output; }
	input = -1;
	ret = rename(temporary, destination);
close_output:
	saved_errno = errno;
	if (output >= 0) close(output);
	unlink(temporary);
	errno = saved_errno;
free_name:
	free(temporary);
close_input:
	saved_errno = errno;
	if (input >= 0) close(input);
	errno = saved_errno;
	return ret;
}

/* Run and reap only this invocation. A daemon's successful -B exit proves
 * initialization, never RF/association or DHCP service. */
int cnc_wifi_run_program(char *const arguments[], unsigned int timeout_ms)
{
	struct timespec start, now, pause = {0, 100000000};
	pid_t child, waited;
	int status, saved_errno;
	long descriptor_limit;
	if (!arguments || !arguments[0] || !*arguments[0] || !timeout_ms || timeout_ms > 30000) {
		errno = EINVAL; return -1;
	}
	if (clock_gettime(CLOCK_MONOTONIC, &start)) return -1;
	descriptor_limit = sysconf(_SC_OPEN_MAX);
	if (descriptor_limit < 0) return -1;
	child = fork(); if (child < 0) return -1;
	if (!child) {
		if (close_range(3, UINT_MAX, 0))
			for (long fd = 3; fd < descriptor_limit; fd++) close(fd);
		execv(arguments[0], arguments);
		_exit(127);
	}
	for (;;) {
		waited = waitpid(child, &status, WNOHANG);
		if (waited == child) {
			if (WIFEXITED(status) && !WEXITSTATUS(status)) return 0;
			errno = EIO; return -1;
		}
		if (waited < 0 && errno != EINTR) return -1;
		if (clock_gettime(CLOCK_MONOTONIC, &now)) goto stop_child;
		if ((now.tv_sec - start.tv_sec) * 1000LL + (now.tv_nsec - start.tv_nsec) / 1000000 >= timeout_ms) {
			errno = ETIMEDOUT; goto stop_child;
		}
		nanosleep(&pause, NULL);
	}
stop_child:
	saved_errno = errno; kill(child, SIGKILL);
	while (waitpid(child, &status, 0) < 0 && errno == EINTR) { }
	errno = saved_errno; return -1;
}
int cnc_wifi_start_station(const char *binary, const char *interface,
			   const char *configuration, const char *pidfile)
{
	if (!binary || !*binary || !interface || !*interface || !configuration || !pidfile) {
		errno = EINVAL; return -1;
	}
	if (cnc_wifi_ensure_station_config(configuration)) return -1;
	char *const arguments[] = {(char *)binary, "-Dnl80211", "-i", (char *)interface,
		"-c", (char *)configuration, "-B", "-P", (char *)pidfile, NULL};
	return cnc_wifi_run_program(arguments, 30000);
}
