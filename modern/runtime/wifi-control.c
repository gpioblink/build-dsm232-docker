// SPDX-License-Identifier: GPL-2.0-only
/* Bounded Unix-datagram supplicant control. No radio or readiness emulation.
 * Command replies and monitor events have separate sockets and consumers.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include "wifi-control.h"

#define STARTUP_EVENTS 32
struct pending_event {
	size_t length;
	unsigned char data[CNC_WIFI_CONTROL_MAX + 1];
};
struct cnc_wifi_control {
	pthread_mutex_t state_lock, request_lock, stop_lock;
	pthread_t thread;
	int command, monitor, cancel[2], stopping, error, started, joined;
	unsigned int timeout_ms, pending_count;
	char directory[64], command_path[80], monitor_path[80];
	cnc_wifi_event_fn event;
	void *data;
	struct pending_event *pending;
};
static int64_t milliseconds(void)
{
	struct timespec time;
	if (clock_gettime(CLOCK_MONOTONIC, &time)) return -1;
	return (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}
static int stopped(struct cnc_wifi_control *control)
{
	int value;
	pthread_mutex_lock(&control->state_lock);
	value = control->stopping;
	pthread_mutex_unlock(&control->state_lock);
	return value;
}
int cnc_wifi_control_alive(struct cnc_wifi_control *control)
{ return control && !stopped(control); }
int cnc_wifi_control_error(struct cnc_wifi_control *control)
{
	int value;
	if (!control) return ENOTCONN;
	pthread_mutex_lock(&control->state_lock);
	value = control->error;
	pthread_mutex_unlock(&control->state_lock);
	return value;
}
void cnc_wifi_control_fail(struct cnc_wifi_control *control, int error)
{
	int saved_errno = errno;
	char wake = 1;
	if (!control) return;
	pthread_mutex_lock(&control->state_lock);
	control->stopping = 1;
	if (!control->error) control->error = error ? error : EIO;
	/* Keep the pipe readable: all concurrent pollers must observe stop. */
	if (control->cancel[1] >= 0) (void)!write(control->cancel[1], &wake, 1);
	pthread_mutex_unlock(&control->state_lock);
	errno = saved_errno;
}
static int event_packet(const unsigned char *data, size_t length)
{
	return (length && data[0] == '<') ||
		(length >= 7 && !memcmp(data, "IFNAME=", 7));
}
static int wait_socket(struct cnc_wifi_control *control, int fd, short events,
		       int64_t deadline)
{
	for (;;) {
		int64_t now;
		int ret;
		struct pollfd descriptors[2] = {{fd, events, 0}, {control->cancel[0], POLLIN, 0}};
		if (stopped(control)) { errno = ESHUTDOWN; return -1; }
		now = milliseconds(); if (now < 0) return -1;
		if (now >= deadline) { errno = ETIMEDOUT; return -1; }
		ret = poll(descriptors, 2, deadline - now > INT_MAX ? INT_MAX : (int)(deadline - now));
		if (ret < 0 && errno == EINTR) continue;
		if (ret < 0) return -1;
		if (!ret) { errno = ETIMEDOUT; return -1; }
		if (descriptors[1].revents || stopped(control)) { errno = ESHUTDOWN; return -1; }
		if (descriptors[0].revents & events) return 0;
		if (descriptors[0].revents) { errno = ECONNRESET; return -1; }
	}
}
static int receive_packet(int fd, unsigned char *buffer, size_t capacity, size_t *length)
{
	struct iovec vector = {.iov_base=buffer, .iov_len=capacity};
	struct msghdr message = {.msg_iov=&vector, .msg_iovlen=1};
	ssize_t n = recvmsg(fd, &message, MSG_DONTWAIT | MSG_TRUNC);
	if (n < 0) return -1;
	if ((size_t)n > capacity || (message.msg_flags & MSG_TRUNC)) { errno = EMSGSIZE; return -1; }
	if (memchr(buffer, '\0', n)) { errno = EPROTO; return -1; }
	buffer[n] = '\0'; *length = n; return 0;
}
static int exchange(struct cnc_wifi_control *control, int fd, const char *command,
		    unsigned char *reply, size_t *length, int collect)
{
	int64_t now = milliseconds(), deadline;
	size_t capacity = *length, size = strlen(command);
	if (now < 0) return -1;
	deadline = now + control->timeout_ms;
	for (;;) {
		ssize_t n;
		if (wait_socket(control, fd, POLLOUT, deadline)) return -1;
		n = send(fd, command, size, MSG_DONTWAIT | MSG_NOSIGNAL);
		if (n == (ssize_t)size) break;
		if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
		if (n >= 0) errno = EIO;
		return -1;
	}
	for (;;) {
		size_t received;
		if (wait_socket(control, fd, POLLIN, deadline)) return -1;
		if (receive_packet(fd, reply, capacity, &received)) {
			if (errno == EINTR || errno == EAGAIN) continue;
			return -1;
		}
		if (event_packet(reply, received)) {
			if (collect) {
				struct pending_event *event;
				if (control->pending_count == STARTUP_EVENTS) { errno = EOVERFLOW; return -1; }
				event = &control->pending[control->pending_count++];
				event->length = received;
				memcpy(event->data, reply, received + 1);
			}
			continue;
		}
		*length = received; return 0;
	}
}
int cnc_wifi_control_request(struct cnc_wifi_control *control, const char *command,
			     char *reply, size_t *length)
{
	unsigned char buffer[CNC_WIFI_CONTROL_MAX + 1];
	size_t received = CNC_WIFI_CONTROL_MAX;
	int ret, saved_errno, cancellation;
	if (!control || !command || !*command || strlen(command) > CNC_WIFI_CONTROL_MAX ||
	    !reply || !length || !*length) { errno = EINVAL; return -1; }
	/* A cancelled SDK caller must not abandon the command mutex mid-request. */
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancellation);
	pthread_mutex_lock(&control->request_lock);
	ret = exchange(control, control->command, command, buffer, &received, 0);
	saved_errno = errno;
	if (!ret) {
		if (received >= *length) { ret = -1; saved_errno = EMSGSIZE; }
		else { memcpy(reply, buffer, received + 1); *length = received; }
	}
	if (ret) cnc_wifi_control_fail(control, saved_errno);
	pthread_mutex_unlock(&control->request_lock);
	pthread_setcancelstate(cancellation, NULL);
	errno = saved_errno;
	return ret;
}
static void *monitor(void *argument)
{
	struct cnc_wifi_control *control = argument;
	unsigned char buffer[CNC_WIFI_CONTROL_MAX + 1];
	for (unsigned int i = 0; i < control->pending_count && !stopped(control); i++)
		control->event(control->pending[i].data, control->pending[i].length, control->data);
	for (;;) {
		struct pollfd descriptors[2] = {{control->monitor, POLLIN, 0}, {control->cancel[0], POLLIN, 0}};
		int ret;
		size_t length;
		if (stopped(control)) break;
		ret = poll(descriptors, 2, 1000);
		if (ret < 0 && errno == EINTR) continue;
		if (ret < 0) { cnc_wifi_control_fail(control, errno); break; }
		if (descriptors[1].revents || stopped(control)) break;
		if (!ret) {
			char reply[16]; length = sizeof(reply);
			if (cnc_wifi_control_request(control, "PING", reply, &length)) break;
			if (length != 5 || memcmp(reply, "PONG\n", 5)) { cnc_wifi_control_fail(control, EPROTO); break; }
			continue;
		}
		if (!(descriptors[0].revents & POLLIN)) { cnc_wifi_control_fail(control, ECONNRESET); break; }
		if (receive_packet(control->monitor, buffer, CNC_WIFI_CONTROL_MAX, &length)) {
			if (errno == EINTR || errno == EAGAIN) continue;
			cnc_wifi_control_fail(control, errno); break;
		}
		if (event_packet(buffer, length)) control->event(buffer, length, control->data);
	}
	return NULL;
}
static int endpoint(const char *local, const char *server)
{
	struct sockaddr_un address = {.sun_family=AF_UNIX};
	int fd, saved_errno;
	if (strlen(local) >= sizeof(address.sun_path) || strlen(server) >= sizeof(address.sun_path)) {
		errno = ENAMETOOLONG; return -1;
	}
	fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	strcpy(address.sun_path, local);
	if (bind(fd, (struct sockaddr *)&address, sizeof(address))) goto fail;
	memset(address.sun_path, 0, sizeof(address.sun_path)); strcpy(address.sun_path, server);
	if (connect(fd, (struct sockaddr *)&address, sizeof(address))) goto fail;
	return fd;
fail:
	saved_errno = errno; close(fd); unlink(local); errno = saved_errno; return -1;
}
int cnc_wifi_control_stop(struct cnc_wifi_control *control)
{
	if (!control) return 0;
	if (control->started && pthread_equal(pthread_self(), control->thread)) { errno = EDEADLK; return -1; }
	pthread_mutex_lock(&control->stop_lock);
	cnc_wifi_control_fail(control, ECANCELED);
	if (control->started && !control->joined) {
		pthread_join(control->thread, NULL); control->joined = 1;
	}
	pthread_mutex_lock(&control->request_lock);
	if (control->monitor >= 0) {
		(void)send(control->monitor, "DETACH", 6, MSG_DONTWAIT | MSG_NOSIGNAL);
		close(control->monitor); control->monitor = -1;
	}
	if (control->command >= 0) { close(control->command); control->command = -1; }
	pthread_mutex_lock(&control->state_lock);
	for (unsigned int i = 0; i < 2; i++)
		if (control->cancel[i] >= 0) { close(control->cancel[i]); control->cancel[i] = -1; }
	pthread_mutex_unlock(&control->state_lock);
	unlink(control->command_path); unlink(control->monitor_path);
	if (*control->directory) rmdir(control->directory);
	pthread_mutex_unlock(&control->request_lock);
	pthread_mutex_unlock(&control->stop_lock);
	return 0;
}
void cnc_wifi_control_destroy(struct cnc_wifi_control *control)
{
	if (!control) return;
	if (cnc_wifi_control_stop(control)) return;
	pthread_mutex_destroy(&control->stop_lock);
	pthread_mutex_destroy(&control->request_lock);
	pthread_mutex_destroy(&control->state_lock);
	free(control->pending); free(control);
}
int cnc_wifi_control_open(struct cnc_wifi_control **result, const char *server,
	unsigned int timeout_ms, cnc_wifi_event_fn event, void *data)
{
	struct cnc_wifi_control *control;
	unsigned char reply[CNC_WIFI_CONTROL_MAX + 1];
	size_t length = CNC_WIFI_CONTROL_MAX;
	int ret, saved_errno;
	if (result) *result = NULL;
	if (!result || !server || !*server || !event || !timeout_ms || timeout_ms > 30000) { errno = EINVAL; return -1; }
	control = calloc(1, sizeof(*control)); if (!control) return -1;
	control->command = control->monitor = control->cancel[0] = control->cancel[1] = -1;
	ret = pthread_mutex_init(&control->state_lock, NULL); if (ret) { free(control); errno = ret; return -1; }
	ret = pthread_mutex_init(&control->request_lock, NULL);
	if (ret) { pthread_mutex_destroy(&control->state_lock); free(control); errno = ret; return -1; }
	ret = pthread_mutex_init(&control->stop_lock, NULL);
	if (ret) { pthread_mutex_destroy(&control->request_lock); pthread_mutex_destroy(&control->state_lock); free(control); errno = ret; return -1; }
	control->timeout_ms = timeout_ms; control->event = event; control->data = data;
	control->pending = calloc(STARTUP_EVENTS, sizeof(*control->pending)); if (!control->pending) goto fail;
	strcpy(control->directory, "/tmp/cnc-wpa-XXXXXX");
	if (!mkdtemp(control->directory)) { *control->directory = 0; goto fail; }
	snprintf(control->command_path, sizeof(control->command_path), "%s/command", control->directory);
	snprintf(control->monitor_path, sizeof(control->monitor_path), "%s/monitor", control->directory);
	if (pipe2(control->cancel, O_NONBLOCK | O_CLOEXEC)) goto fail;
	control->command = endpoint(control->command_path, server); if (control->command < 0) goto fail;
	control->monitor = endpoint(control->monitor_path, server); if (control->monitor < 0) goto fail;
	if (exchange(control, control->monitor, "ATTACH", reply, &length, 1)) goto fail;
	if (length != 3 || memcmp(reply, "OK\n", 3)) { errno = EACCES; goto fail; }
	ret = pthread_create(&control->thread, NULL, monitor, control);
	if (ret) { errno = ret; goto fail; }
	control->started = 1; *result = control; return 0;
fail:
	saved_errno = errno; cnc_wifi_control_destroy(control); errno = saved_errno; return -1;
}
