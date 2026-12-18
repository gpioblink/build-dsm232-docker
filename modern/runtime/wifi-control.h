/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_WIFI_CONTROL_H
#define CNC_WIFI_CONTROL_H
#include <stddef.h>
#define CNC_WIFI_CONTROL_MAX 4096
struct cnc_wifi_control;
typedef void (*cnc_wifi_event_fn)(unsigned char *, size_t, void *);
/* Event callbacks may run before open returns. stop waits for callbacks;
 * it must be called outside the event callback. destroy requires all callers
 * to have released their references, after stop. */
int cnc_wifi_control_open(struct cnc_wifi_control **result, const char *server,
	unsigned int timeout_ms, cnc_wifi_event_fn event, void *data);
/* *length is reply capacity including the terminator; returns payload length. */
int cnc_wifi_control_request(struct cnc_wifi_control *control, const char *command,
	char *reply, size_t *length);
int cnc_wifi_control_alive(struct cnc_wifi_control *control);
int cnc_wifi_control_error(struct cnc_wifi_control *control);
void cnc_wifi_control_fail(struct cnc_wifi_control *control, int error);
int cnc_wifi_control_stop(struct cnc_wifi_control *control);
void cnc_wifi_control_destroy(struct cnc_wifi_control *control);
#endif
