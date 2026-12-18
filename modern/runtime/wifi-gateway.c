// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "wifi-gateway.h"
#ifndef CNC_GATEWAY_TIMEOUT_MS
#define CNC_GATEWAY_TIMEOUT_MS 2000
#endif
struct gateway_candidate {
	uint32_t interface,metric,address;
	int found;
};
static _Atomic uint32_t gateway_sequence;
static int gateway_now(uint64_t *value)
{
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time))return -1;
	*value=(uint64_t)time.tv_sec*1000000000+time.tv_nsec;return 0;
}
static int gateway_wait(int fd,short events,uint64_t deadline)
{
	for(;;) {
		uint64_t now;struct pollfd descriptor={fd,events,0};int ret;
		if(gateway_now(&now))return -1;
		if(now>=deadline){errno=ETIMEDOUT;return -1;}
		ret=poll(&descriptor,1,(int)((deadline-now+999999)/1000000));
		if(ret<0&&errno==EINTR)continue;
		if(ret<0)return -1;
		if(!ret){errno=ETIMEDOUT;return -1;}
		if(descriptor.revents&events)return 0;
		if(descriptor.revents){errno=EIO;return -1;}
	}
}
static int gateway_route(const unsigned char *bytes,size_t length,
	uint32_t selected,struct gateway_candidate *best)
{
	struct rtmsg route;
	uint32_t table,interface=0,metric=0,address=0,destination=0;
	unsigned int seen=0;int unsupported=0;
	if(length<sizeof(route)){errno=EPROTO;return -1;}
	memcpy(&route,bytes,sizeof(route));bytes+=sizeof(route);length-=sizeof(route);
	if(route.rtm_family!=AF_INET)return 0;
	table=route.rtm_table;
	while(length) {
		struct rtattr attribute;uint32_t value=0;unsigned int bit=0;size_t step;
		if(length<sizeof(attribute)){errno=EPROTO;return -1;}
		memcpy(&attribute,bytes,sizeof(attribute));
		if(attribute.rta_len<sizeof(attribute)||attribute.rta_len>length){errno=EPROTO;return -1;}
		switch(attribute.rta_type) {
		case RTA_TABLE:bit=1;break;
		case RTA_OIF:bit=2;break;
		case RTA_PRIORITY:bit=4;break;
		case RTA_GATEWAY:bit=8;break;
		case RTA_DST:bit=16;break;
		case RTA_MULTIPATH:case RTA_VIA:case RTA_NH_ID:unsupported=1;break;
		default:break;
		}
		if(bit) {
			if((seen&bit)||attribute.rta_len!=RTA_LENGTH(sizeof(value))){errno=EPROTO;return -1;}
			seen|=bit;memcpy(&value,bytes+sizeof(attribute),sizeof(value));
			switch(bit) {
			case 1:table=value;break;
			case 2:interface=value;break;
			case 4:metric=value;break;
			case 8:address=value;break;
			case 16:destination=value;break;
			}
		}
		step=RTA_ALIGN(attribute.rta_len);
		if(step>length) {if(attribute.rta_len!=length){errno=EPROTO;return -1;}step=length;}
		bytes+=step;length-=step;
	}
	if(table!=RT_TABLE_MAIN||route.rtm_dst_len||route.rtm_src_len||route.rtm_tos||
	   route.rtm_type!=RTN_UNICAST||(route.rtm_flags&RTM_F_CLONED)||destination)return 0;
	/* These layouts need nexthop/policy-aware route modification, which the
	 * SDK's later route-del command cannot express. Never invent a gateway
	 * from an incomplete snapshot or delete an unrelated ECMP route. */
	if(unsupported){errno=EOPNOTSUPP;return -1;}
	if(!interface||(selected&&interface!=selected))return 0;
	if(!best->found||metric<best->metric) {
		best->found=1;best->interface=interface;best->metric=metric;best->address=address;
	}
	return 0;
}
/* All wire headers/scalars are copied, so unaligned ARM buffers are valid. */
static int gateway_messages(const unsigned char *bytes,size_t length,
	uint32_t sequence,uint32_t port,uint32_t selected,
	struct gateway_candidate *best,int *done)
{
	while(length) {
		struct nlmsghdr header;size_t step,payload;const unsigned char *data;
		if(length<sizeof(header)){errno=EPROTO;return -1;}
		memcpy(&header,bytes,sizeof(header));
		if(header.nlmsg_len<sizeof(header)||header.nlmsg_len>length){errno=EPROTO;return -1;}
		step=NLMSG_ALIGN(header.nlmsg_len);
		if(step>length){if(header.nlmsg_len!=length){errno=EPROTO;return -1;}step=length;}
		payload=header.nlmsg_len-sizeof(header);data=bytes+sizeof(header);
		if(header.nlmsg_seq==sequence&&header.nlmsg_pid==port) {
			int status;
			if(*done){errno=EPROTO;return -1;}
			if(header.nlmsg_flags&NLM_F_DUMP_INTR){errno=EAGAIN;return -1;}
			switch(header.nlmsg_type) {
			case NLMSG_NOOP:break;
			case NLMSG_OVERRUN:errno=ENOBUFS;return -1;
			case NLMSG_ERROR:
				if(payload<sizeof(struct nlmsgerr)){errno=EPROTO;return -1;}
				memcpy(&status,data,sizeof(status));
				if(status>0||status< -4095){errno=EPROTO;return -1;}
				if(status){errno=-status;return -1;}break;
			case NLMSG_DONE:
				if(payload<sizeof(status)){errno=EPROTO;return -1;}
				memcpy(&status,data,sizeof(status));
				if(status>0||status< -4095){errno=EPROTO;return -1;}
				if(status){errno=-status;return -1;}*done=1;break;
			case RTM_NEWROUTE:
				if(!(header.nlmsg_flags&NLM_F_MULTI)){errno=EPROTO;return -1;}
				if(gateway_route(data,payload,selected,best))return -1;
				break;
			default:errno=EPROTO;return -1;
			}
		}
		bytes+=step;length-=step;
	}
	return 0;
}
static int gateway_query(int fd,uint32_t selected,char *output,size_t capacity,uint64_t deadline)
{
 struct {struct nlmsghdr header;struct rtmsg route;} request={0};
 struct sockaddr_nl local={.nl_family=AF_NETLINK},kernel={.nl_family=AF_NETLINK};
 struct gateway_candidate best={0};
 int done=0;socklen_t local_length=sizeof(local);
	if(bind(fd,(struct sockaddr *)&local,sizeof(local)))goto out;
	if(getsockname(fd,(struct sockaddr *)&local,&local_length))goto out;
	if(local_length!=sizeof(local)||local.nl_family!=AF_NETLINK||!local.nl_pid){errno=EPROTO;goto out;}
	if(connect(fd,(struct sockaddr *)&kernel,sizeof(kernel)))goto out;
	request.header.nlmsg_len=sizeof(request);request.header.nlmsg_type=RTM_GETROUTE;
	request.header.nlmsg_flags=NLM_F_REQUEST|NLM_F_DUMP|NLM_F_ACK;
	do {request.header.nlmsg_seq=atomic_fetch_add(&gateway_sequence,1)+1;}while(!request.header.nlmsg_seq);
	request.header.nlmsg_pid=local.nl_pid;request.route.rtm_family=AF_INET;request.route.rtm_table=RT_TABLE_MAIN;
	for(;;) {
		ssize_t sent;
		if(gateway_wait(fd,POLLOUT,deadline))goto out;
		sent=send(fd,&request,sizeof(request),MSG_DONTWAIT|MSG_NOSIGNAL);
		if(sent==(ssize_t)sizeof(request))break;
		if(sent<0&&(errno==EINTR||errno==EAGAIN))continue;
		if(sent>=0)errno=EIO;
		goto out;
	}
	while(!done) {
		unsigned char bytes[65536];struct sockaddr_nl sender={0};
		struct iovec vector={bytes,sizeof(bytes)};
		struct msghdr message={.msg_name=&sender,.msg_namelen=sizeof(sender),.msg_iov=&vector,.msg_iovlen=1};
		ssize_t count;
		if(gateway_wait(fd,POLLIN,deadline))goto out;
		count=recvmsg(fd,&message,MSG_DONTWAIT|MSG_TRUNC);
		if(count<0&&(errno==EINTR||errno==EAGAIN))continue;
		if(count<0)goto out;
		if(message.msg_flags&MSG_TRUNC||(size_t)count>sizeof(bytes)){errno=EMSGSIZE;goto out;}
		if(message.msg_namelen!=sizeof(sender)||sender.nl_family!=AF_NETLINK||sender.nl_pid||sender.nl_groups){errno=EPROTO;goto out;}
		if(!count){errno=EPROTO;goto out;}
		if(gateway_messages(bytes,(size_t)count,request.header.nlmsg_seq,local.nl_pid,selected,&best,&done))goto out;
	}
	if(best.found&&best.address&&!inet_ntop(AF_INET,&best.address,output,capacity))goto out;
	return 0;
out:
	return -1;
}
int cnc_wifi_gateway(const char *interface,char *output,size_t capacity)
{
 uint32_t selected=0;uint64_t now,deadline;
 int fd,error,result,previous_cancel;
 if(output&&capacity)output[0]=0;
 if(!output||capacity<INET_ADDRSTRLEN){errno=EINVAL;return -1;}
 if(interface) {
  if(!*interface||strnlen(interface,IF_NAMESIZE)>=IF_NAMESIZE){errno=EINVAL;return -1;}
  selected=if_nametoindex(interface);if(!selected){if(!errno)errno=ENODEV;return -1;}
 }
 if(gateway_now(&now))return -1;
 deadline=now+(uint64_t)CNC_GATEWAY_TIMEOUT_MS*1000000;
 /* Defer cancellation only across this bounded transaction, then close
  * before restoring it. There is no abandoned descriptor or mutable shared
  * route buffer. A pending deferred cancellation is delivered after cleanup. */
 error=pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous_cancel);
 if(error){errno=error;return -1;}
 fd=socket(AF_NETLINK,SOCK_RAW|SOCK_NONBLOCK|SOCK_CLOEXEC,NETLINK_ROUTE);
 result=fd<0?-1:gateway_query(fd,selected,output,capacity,deadline);error=errno;
 if(fd>=0)close(fd);
 pthread_setcancelstate(previous_cancel,NULL);
 if(previous_cancel==PTHREAD_CANCEL_ENABLE)pthread_testcancel();
 errno=error;return result;
}

int mygateway(char *output)
{
	return cnc_wifi_gateway(NULL,output,INET_ADDRSTRLEN);
}
