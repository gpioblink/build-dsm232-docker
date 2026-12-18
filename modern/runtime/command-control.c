// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include "command-control.h"
#include "command-protocol.h"
struct cnc_command_control {
	pthread_mutex_t state,request;
	int cancel[2],stopped;
	uint16_t port;
};
static pthread_mutex_t command_ids=PTHREAD_MUTEX_INITIALIZER;
static uint32_t command_sequence;
static int command_now(uint64_t *now)
{
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time))return -1;
	*now=(uint64_t)time.tv_sec*1000000000+time.tv_nsec;return 0;
}
static int command_stopped(struct cnc_command_control *control)
{
	int stopped;
	pthread_mutex_lock(&control->state);stopped=control->stopped;pthread_mutex_unlock(&control->state);
	return stopped;
}
void cnc_command_stop(struct cnc_command_control *control)
{
	int error=errno;unsigned char wake=1;
	if(!control)return;
	pthread_mutex_lock(&control->state);
	control->stopped=1;(void)!write(control->cancel[1],&wake,1);
	pthread_mutex_unlock(&control->state);errno=error;
}
int cnc_command_open(struct cnc_command_control **result,uint16_t port)
{
	struct cnc_command_control *control;
	int error;
	if(result)*result=NULL;
	if(!result||!port){errno=EINVAL;return -1;}
	control=calloc(1,sizeof(*control));if(!control)return -1;
	control->port=port;control->cancel[0]=control->cancel[1]=-1;
	error=pthread_mutex_init(&control->state,NULL);if(error)goto free;
	error=pthread_mutex_init(&control->request,NULL);if(error)goto state;
	if(pipe2(control->cancel,O_CLOEXEC|O_NONBLOCK)) {error=errno;goto request;}
	*result=control;return 0;
request:pthread_mutex_destroy(&control->request);
state:pthread_mutex_destroy(&control->state);
free:free(control);errno=error;return -1;
}
void cnc_command_destroy(struct cnc_command_control *control)
{
	if(!control)return;
	cnc_command_stop(control);
	close(control->cancel[0]);close(control->cancel[1]);
	pthread_mutex_destroy(&control->request);pthread_mutex_destroy(&control->state);free(control);
}
static int command_wait(struct cnc_command_control *control,int fd,short events,uint64_t deadline)
{
	for(;;) {
		uint64_t now;int ret;
		struct pollfd descriptors[2]={{fd,events,0},{control->cancel[0],POLLIN,0}};
		if(command_stopped(control)){errno=ESHUTDOWN;return -1;}
		if(command_now(&now))return -1;
		if(now>=deadline){errno=ETIMEDOUT;return -1;}
		ret=poll(descriptors,2,(int)((deadline-now+999999)/1000000));
		if(ret<0&&errno==EINTR)continue;
		if(ret<0)return -1;
		if(!ret){errno=ETIMEDOUT;return -1;}
		if(descriptors[1].revents||command_stopped(control)){errno=ESHUTDOWN;return -1;}
		if(descriptors[0].revents&events)return 0;
		if(descriptors[0].revents){errno=ECONNRESET;return -1;}
	}
}
int cnc_command_request(struct cnc_command_control *control,const char *command,unsigned int timeout_ms,int *result)
{
	unsigned char packet[CNC_COMMAND_HEADER+CNC_COMMAND_MAX],reply[CNC_COMMAND_REPLY];
	struct sockaddr_in peer={.sin_family=AF_INET};
	struct timespec absolute;
	uint64_t now,deadline,id;
	size_t length;
	int descriptor=-1,ret=-1,error,previous_cancel,locked=0;
	if(result)*result=CNC_COMMAND_UNKNOWN;
	if(!control||!command||!timeout_ms||timeout_ms>CNC_COMMAND_TIMEOUT){errno=EINVAL;return -1;}
	length=strnlen(command,CNC_COMMAND_MAX+1);
	if(!length||length>CNC_COMMAND_MAX){errno=EMSGSIZE;return -1;}
	if(command_now(&now))return -1;
	deadline=now+(uint64_t)timeout_ms*1000000;
	absolute.tv_sec=deadline/1000000000;absolute.tv_nsec=deadline%1000000000;
	error=pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous_cancel);if(error){errno=error;return -1;}
	error=pthread_mutex_clocklock(&control->request,CLOCK_MONOTONIC,&absolute);
	if(error){errno=error;goto out;}locked=1;
	if(command_stopped(control)){errno=ESHUTDOWN;goto out;}
	if(command_now(&now))goto out;
	if(now>=deadline){errno=ETIMEDOUT;goto out;}
	pthread_mutex_lock(&command_ids);
	if(command_sequence==UINT32_MAX){pthread_mutex_unlock(&command_ids);errno=EOVERFLOW;goto out;}
	id=((uint64_t)(uint32_t)getpid()<<32)|++command_sequence;
	pthread_mutex_unlock(&command_ids);
	memcpy(packet,cnc_command_request_magic,8);cnc_command_put64(packet+8,id);cnc_command_put64(packet+16,deadline);
	memcpy(packet+CNC_COMMAND_HEADER,command,length);
	descriptor=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);if(descriptor<0)goto out;
	peer.sin_addr.s_addr=htonl(INADDR_LOOPBACK);peer.sin_port=htons(control->port);
	if(connect(descriptor,(struct sockaddr *)&peer,sizeof(peer)))goto out;
	for(;;) {
		ssize_t sent;
		if(command_wait(control,descriptor,POLLOUT,deadline))goto out;
		sent=send(descriptor,packet,CNC_COMMAND_HEADER+length,MSG_DONTWAIT|MSG_NOSIGNAL);
		if(sent==(ssize_t)(CNC_COMMAND_HEADER+length))break;
		if(sent<0&&(errno==EINTR||errno==EAGAIN))continue;
		if(sent>=0)errno=EIO;
		goto out;
	}
	for(;;) {
		struct iovec vector={reply,sizeof(reply)};
		struct msghdr message={.msg_iov=&vector,.msg_iovlen=1};
		ssize_t received;
		if(command_wait(control,descriptor,POLLIN,deadline))goto out;
		received=recvmsg(descriptor,&message,MSG_DONTWAIT|MSG_TRUNC);
		if(received<0&&(errno==EINTR||errno==EAGAIN))continue;
		if(received<0)goto out;
		if(received>=16&&!memcmp(reply,cnc_command_reply_magic,8)&&cnc_command_get64(reply+8)!=id)continue;
		if(received!=CNC_COMMAND_REPLY||(message.msg_flags&MSG_TRUNC)||memcmp(reply,cnc_command_reply_magic,8)||cnc_command_get64(reply+8)!=id){errno=EPROTO;goto out;}
		int status=cnc_command_get_result(reply+16);
		if(status< -4095||status>511){errno=EPROTO;goto out;}
		if(result)*result=status;
		if(!status){ret=0;break;}
		errno=status<0?-status:EREMOTEIO;break;
	}
out:
	error=errno;if(descriptor>=0)close(descriptor);
	if(locked)pthread_mutex_unlock(&control->request);
	pthread_setcancelstate(previous_cancel,NULL);errno=error;return ret;
}
