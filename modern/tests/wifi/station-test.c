// SPDX-License-Identifier: GPL-2.0-only
/* Actual temporary files/fork/exec/wait. Only selected file errors and the
 * deadline clock are injected. The child below is a process fixture, no RF. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum fault { NONE, INTERRUPT_WRITE, SHORT_WRITE, FAIL_WRITE, ZERO_WRITE, FAIL_SYNC,
	FAIL_CLOSE, FAIL_LINK, RACE_VALID, RACE_EMPTY };
static enum fault fault;
static int temporary_fd = -1, forced_deadline, clock_calls;
static ssize_t test_write(int fd, const void *data, size_t size)
{
	if (fd == temporary_fd) {
		if (fault == INTERRUPT_WRITE) { fault = NONE; errno = EINTR; return -1; }
		if (fault == FAIL_WRITE) { errno = EIO; return -1; }
		if (fault == ZERO_WRITE) return 0;
		if (fault == SHORT_WRITE && size > 3) size = 3;
	}
	return write(fd, data, size);
}
static int test_mkstemp(char *name) { return temporary_fd = mkstemp(name); }
static int test_fsync(int fd) { if (fault == FAIL_SYNC) { errno = EIO; return -1; } return fsync(fd); }
static int test_close(int fd)
{
	int ret = close(fd);
	if (fault == FAIL_CLOSE && fd == temporary_fd) { errno = EIO; return -1; }
	return ret;
}
static int test_link(const char *from, const char *to)
{
	if (fault == FAIL_LINK) { errno = EACCES; return -1; }
	if (fault == RACE_VALID || fault == RACE_EMPTY) {
		int fd = open(to, O_CREAT | O_EXCL | O_WRONLY, 0600); assert(fd >= 0);
		if (fault == RACE_VALID) assert(write(fd, "winner\n", 7) == 7);
		assert(!close(fd)); errno = EEXIST; return -1;
	}
	return link(from, to);
}
static int test_clock(clockid_t id, struct timespec *time)
{
	int ret = clock_gettime(id, time);
	if (forced_deadline && ++clock_calls > 1) time->tv_sec += 31;
	return ret;
}
#define write test_write
#define mkstemp test_mkstemp
#define fsync test_fsync
#define close test_close
#define link test_link
#define clock_gettime test_clock
#include "wifi-station.c"
#undef write
#undef mkstemp
#undef fsync
#undef close
#undef link
#undef clock_gettime

static void put_file(const char *name, const char *value)
{
	int fd = open(name, O_CREAT | O_TRUNC | O_WRONLY, 0600); assert(fd >= 0);
	assert(write(fd, value, strlen(value)) == (ssize_t)strlen(value)); assert(!close(fd));
}
static size_t contents(const char *path, char *buffer, size_t size)
{
	int fd = open(path, O_RDONLY); assert(fd >= 0); ssize_t n = read(fd, buffer, size); assert(n >= 0);
	assert(!close(fd)); return n;
}
static void no_temporary_files(void)
{
	DIR *directory = opendir("."); assert(directory); struct dirent *entry;
	while ((entry = readdir(directory))) assert(!strstr(entry->d_name, "sta.conf."));
	assert(!closedir(directory));
}
static int child(int argc, char **argv)
{
	assert(argc == 9 && !strcmp(argv[1], "-Dnl80211") && !strcmp(argv[2], "-i"));
	assert(!strcmp(argv[3], "wlan0") && !strcmp(argv[4], "-c") && !strcmp(argv[6], "-B") && !strcmp(argv[7], "-P"));
	char buffer[4096]; assert(contents(argv[5], buffer, sizeof(buffer)) > 0);
	const char *guard = getenv("CNC_TEST_GUARD_FD");
	if (guard) { errno = 0; assert(fcntl(atoi(guard), F_GETFD) == -1 && errno == EBADF); }
	if (strstr(argv[8], "failure")) return 42;
	if (strstr(argv[8], "signal")) raise(SIGTERM);
	if (strstr(argv[8], "timeout")) for (;;) pause();
	put_file(argv[8], "child initialized\n"); return 0;
}
int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "-Dnl80211")) return child(argc, argv);
	assert(argc == 2); char original[1024];
	size_t original_size = contents(argv[1], original, sizeof(original));
	assert(original_size == sizeof(station_template) - 1 && !memcmp(original, station_template, original_size));
	char directory[] = "/tmp/cnc-station-test-XXXXXX", buffer[4096];
	assert(mkdtemp(directory) && !chdir(directory)); int cases = 0;
	assert(!cnc_wifi_ensure_station_config("sta.conf"));
	assert(contents("sta.conf", buffer, sizeof(buffer)) == original_size && !memcmp(buffer, original, original_size));
	struct stat st; assert(!stat("sta.conf", &st) && (st.st_mode & 0777) == 0600); cases++;
	put_file("sta.conf", "custom=preserved\n"); assert(!cnc_wifi_ensure_station_config("sta.conf"));
	assert(contents("sta.conf", buffer, sizeof(buffer)) == 17 && !memcmp(buffer, "custom=preserved\n", 17)); cases++;
	put_file("sta.conf", ""); assert(cnc_wifi_ensure_station_config("sta.conf") == -1 && errno == EINVAL); cases++;
	assert(!unlink("sta.conf") && !mkdir("sta.conf", 0700));
	assert(cnc_wifi_ensure_station_config("sta.conf") == -1 && errno == EINVAL); cases++;
	assert(!rmdir("sta.conf") && !mkfifo("sta.conf", 0600));
	assert(cnc_wifi_ensure_station_config("sta.conf") == -1 && errno == EINVAL); cases++;
	assert(!unlink("sta.conf")); assert(cnc_wifi_ensure_station_config("missing/sta.conf") == -1 && errno == ENOENT); cases++;
	for (fault = INTERRUPT_WRITE; fault <= SHORT_WRITE; ) {
		enum fault current = fault; assert(!cnc_wifi_ensure_station_config("sta.conf"));
		assert(contents("sta.conf", buffer, sizeof(buffer)) == original_size && !memcmp(buffer, original, original_size));
		assert(!unlink("sta.conf")); no_temporary_files(); cases++; fault = current + 1;
	}
	for (fault = FAIL_WRITE; fault <= FAIL_LINK; fault++) {
		assert(cnc_wifi_ensure_station_config("sta.conf") == -1);
		assert(access("sta.conf", F_OK) == -1 && errno == ENOENT); no_temporary_files(); cases++;
	}
	fault = RACE_VALID; assert(!cnc_wifi_ensure_station_config("sta.conf"));
	assert(contents("sta.conf", buffer, sizeof(buffer)) == 7 && !memcmp(buffer, "winner\n", 7));
	assert(!unlink("sta.conf")); no_temporary_files(); cases++;
	fault = RACE_EMPTY; assert(cnc_wifi_ensure_station_config("sta.conf") == -1 && errno == EINVAL);
	assert(!stat("sta.conf", &st) && !st.st_size && !unlink("sta.conf")); no_temporary_files(); cases++;
	fault = NONE;
	char configuration[PATH_MAX], pidfile[PATH_MAX];
	assert(snprintf(configuration, sizeof(configuration), "%s/sta.conf", directory) > 0);
	assert(snprintf(pidfile, sizeof(pidfile), "%s/success.pid", directory) > 0);
	assert(!cnc_wifi_start_station("/proc/self/exe", "wlan0", configuration, pidfile));
	assert(contents(pidfile, buffer, sizeof(buffer)) == 18); cases++;
	assert(snprintf(pidfile, sizeof(pidfile), "%s/failure.pid", directory) > 0);
	assert(cnc_wifi_start_station("/proc/self/exe", "wlan0", configuration, pidfile) == -1 && errno == EIO); cases++;
	assert(cnc_wifi_start_station("/does/not/exist", "wlan0", configuration, pidfile) == -1 && errno == EIO); cases++;
	assert(snprintf(pidfile, sizeof(pidfile), "%s/signal.pid", directory) > 0);
	assert(cnc_wifi_start_station("/proc/self/exe", "wlan0", configuration, pidfile) == -1 && errno == EIO); cases++;
	forced_deadline = 1; clock_calls = 0;
	assert(snprintf(pidfile, sizeof(pidfile), "%s/timeout.pid", directory) > 0);
	assert(cnc_wifi_start_station("/proc/self/exe", "wlan0", configuration, pidfile) == -1 && errno == ETIMEDOUT);
	int status; assert(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD); cases++; forced_deadline = 0;
	put_file(configuration, ""); assert(cnc_wifi_start_station("/proc/self/exe", "wlan0", configuration, pidfile) == -1 && errno == EINVAL); cases++;
	assert(!unlink(configuration)); int socket_fd[2]; assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, socket_fd));
	char guard[32]; snprintf(guard, sizeof(guard), "%d", socket_fd[0]); assert(!setenv("CNC_TEST_GUARD_FD", guard, 1));
	assert(snprintf(pidfile, sizeof(pidfile), "%s/descriptors.pid", directory) > 0);
	assert(!cnc_wifi_start_station("/proc/self/exe", "wlan0", configuration, pidfile)); cases++;
	assert(!close(socket_fd[0]) && !close(socket_fd[1])); no_temporary_files();
	assert(!unsetenv("CNC_TEST_GUARD_FD"));
	put_file("saved.conf", "network={\nssid=\"saved-network\"\npsk=\"fixture-only\"\n}\n");
	put_file("sta.conf", "old active\n");
	assert(!cnc_wifi_restore_station_config("saved.conf", "sta.conf"));
	char saved[4096]; size_t saved_size=contents("saved.conf",saved,sizeof(saved));
	assert(contents("sta.conf",buffer,sizeof(buffer))==saved_size&&!memcmp(buffer,saved,saved_size)); cases++;
	assert(cnc_wifi_restore_station_config("missing.conf","sta.conf")==-1&&errno==ENOENT); cases++;
	put_file("empty.conf", ""); assert(cnc_wifi_restore_station_config("empty.conf","sta.conf")==-1&&errno==EINVAL); cases++;
	assert(!mkdir("saved-dir",0700)); assert(cnc_wifi_restore_station_config("saved-dir","sta.conf")==-1&&errno==EINVAL); assert(!rmdir("saved-dir")); cases++;
	assert(!mkfifo("saved-fifo",0600)); assert(cnc_wifi_restore_station_config("saved-fifo","sta.conf")==-1&&errno==EINVAL); cases++;
	assert(cnc_wifi_restore_station_config("saved.conf","saved.conf")==-1&&errno==EINVAL); cases++;
	for(enum fault injected=FAIL_WRITE;injected<=FAIL_SYNC;injected+=2) {
		fault=injected; assert(cnc_wifi_restore_station_config("saved.conf","sta.conf")==-1);
		fault=NONE; assert(contents("sta.conf",buffer,sizeof(buffer))==saved_size&&!memcmp(buffer,saved,saved_size));
		assert(contents("saved.conf",buffer,sizeof(buffer))==saved_size&&!memcmp(buffer,saved,saved_size)); no_temporary_files(); cases++;
	}
	DIR *dir = opendir("."); assert(dir); struct dirent *entry;
	while ((entry = readdir(dir))) if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) assert(!unlink(entry->d_name));
	assert(!closedir(dir) && !chdir("/") && !rmdir(directory));
	printf("PASSED_CASES=%d\n", cases); return 0;
}
