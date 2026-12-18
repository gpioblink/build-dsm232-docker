// SPDX-License-Identifier: GPL-2.0-only
/* Deliver SIGTERM immediately before the real idle poll, after the daemon
 * already tested its shutdown flag. Real loopback/readiness lifecycle runs. */
#define _GNU_SOURCE
#include <poll.h>
#include <signal.h>
#include <stdio.h>
static int stop_before_poll(struct pollfd *fds,nfds_t count,int timeout)
{
    if(count==1) {
        fputs("STOP_BEFORE_IDLE_POLL\n",stderr);
        if(raise(SIGTERM))return -1;
    }
    return poll(fds,count,timeout);
}
#define poll stop_before_poll
#include "command-daemon.c"
