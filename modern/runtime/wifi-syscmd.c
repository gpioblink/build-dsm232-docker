// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "syscmd.h"
#include "command-control.h"
#include "command-protocol.h"
static pthread_mutex_t registration=PTHREAD_MUTEX_INITIALIZER,state=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t idle=PTHREAD_COND_INITIALIZER;
static struct cnc_command_control *client;
static unsigned int references;
static int stopping;
int syscmd_init(void)
{
	int ret=0,error,previous;
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous);
	pthread_mutex_lock(&registration);pthread_mutex_lock(&state);
	if(!client) {ret=cnc_command_open(&client,CNC_COMMAND_PORT);if(!ret)stopping=0;}
	error=errno;pthread_mutex_unlock(&state);pthread_mutex_unlock(&registration);
	pthread_setcancelstate(previous,NULL);errno=error;return ret;
}
void syscmd_fin(void)
{
	struct cnc_command_control *old;
	int previous;
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous);
	pthread_mutex_lock(&registration);pthread_mutex_lock(&state);
	stopping=1;old=client;cnc_command_stop(old);
	while(references)pthread_cond_wait(&idle,&state);
	client=NULL;pthread_mutex_unlock(&state);
	cnc_command_destroy(old);pthread_mutex_unlock(&registration);
	pthread_setcancelstate(previous,NULL);
}
int mysystem(char *command)
{
	struct cnc_command_control *control;
	int ret,error,status,previous;
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous);
	pthread_mutex_lock(&state);control=stopping?NULL:client;if(control)references++;pthread_mutex_unlock(&state);
	if(!control){pthread_setcancelstate(previous,NULL);errno=ENOTCONN;return -1;}
	ret=cnc_command_request(control,command,CNC_COMMAND_TIMEOUT,&status);error=errno;
	pthread_mutex_lock(&state);if(!--references)pthread_cond_broadcast(&idle);pthread_mutex_unlock(&state);
	if(ret) {
		if(status==CNC_COMMAND_UNKNOWN)fprintf(stderr,"SDK command reply unavailable: %s\n",strerror(error));
		else fprintf(stderr,"SDK command failed: %s (status %d)\n",strerror(error),status);
	}
	pthread_setcancelstate(previous,NULL);errno=error;return ret;
}
