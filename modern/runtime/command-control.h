/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_COMMAND_CONTROL_H
#define CNC_COMMAND_CONTROL_H
#include <stdint.h>
#define CNC_COMMAND_UNKNOWN INT32_MIN
struct cnc_command_control;
int cnc_command_open(struct cnc_command_control **result,uint16_t port);
/* A request is sent once, with a unique ID and absolute monotonic deadline.
 * No automatic retry: a lost reply does not establish command non-execution.
 * result starts as CNC_COMMAND_UNKNOWN; a valid reply supplies the shell exit
 * code, 256+signal, or negative server errno. No reply implies no known outcome.
 * The call returns zero only for shell exit zero. Cancellation is disabled
 * during the bounded call; stop wakes in-flight I/O and rejects queued work.
 */
int cnc_command_request(struct cnc_command_control *control,const char *command,
	unsigned int timeout_ms,int *result);
void cnc_command_stop(struct cnc_command_control *control);
/* Caller must release/join all request references before destroy. */
void cnc_command_destroy(struct cnc_command_control *control);
#endif
