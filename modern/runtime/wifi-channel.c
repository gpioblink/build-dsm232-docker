// SPDX-License-Identifier: GPL-2.0-only
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <limits.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "wifi-channel.h"

#define CHANNELS 13
#define MAX_BSS 4096
#define RECEIVE_SIZE 65536
struct attribute { const unsigned char *data; size_t length; };
struct message { uint32_t bytes[256]; size_t length; int header; };
struct frequency { unsigned int seen, disabled, forbidden; };
struct observed_bss { unsigned char address[6]; uint16_t frequency, weight; };
struct channel_state {
	int socket, if_socket, family, group, ifindex, iftype;
	uint32_t port, sequence, wiphy;
	int64_t deadline;
	uint64_t scan_start;
	int scan_event, ack, done, data, ap_supported;
	const char *resolve_name;
	short flags;
	struct frequency frequencies[CHANNELS];
	struct observed_bss bss[MAX_BSS];
	unsigned int bss_count;
	unsigned char receive[RECEIVE_SIZE];
};
static int64_t channel_now(void)
{
	struct timespec time;
	if (clock_gettime(CLOCK_MONOTONIC,&time)) return -1;
	return (int64_t)time.tv_sec*1000+time.tv_nsec/1000000;
}
static int boot_now(uint64_t *result)
{
	struct timespec time;
	if (clock_gettime(CLOCK_BOOTTIME,&time)) return -1;
	*result=(uint64_t)time.tv_sec*1000000000+time.tv_nsec;return 0;
}
static int malformed(void) { errno=EBADMSG;return -1; }
/* All reads are copied: ARM need not tolerate unaligned netlink values. */
static int attributes(const void *buffer,size_t length,struct attribute *items,size_t count)
{
	const unsigned char *cursor=buffer;
	memset(items,0,count*sizeof(*items));
	while (length) {
		struct nlattr header;
		size_t size;
		unsigned int type;
		if (length<NLA_HDRLEN) return malformed();
		memcpy(&header,cursor,sizeof(header));size=header.nla_len;
		if (size<NLA_HDRLEN||size>length||NLA_ALIGN(size)>length) return malformed();
		type=header.nla_type&NLA_TYPE_MASK;
		if (type<count) {
			if ((items[type].data&&(items[type].length||size!=NLA_HDRLEN))||(header.nla_type&NLA_F_NET_BYTEORDER)) return malformed();
			items[type]=(struct attribute){cursor+NLA_HDRLEN,size-NLA_HDRLEN};
		}
		cursor+=NLA_ALIGN(size);length-=NLA_ALIGN(size);
	}
	return 0;
}
static int u32_value(struct attribute value,uint32_t *result)
{
	if (!value.data||value.length!=4) return malformed();
	memcpy(result,value.data,4);return 0;
}
static int flag_value(struct attribute value)
{
	if (value.data&&value.length) return malformed();
	return !!value.data;
}
static int string_is(struct attribute value,const char *text)
{ return value.data&&value.length==strlen(text)+1&&!memcmp(value.data,text,value.length); }
static void begin_message(struct channel_state *state,struct message *message,int family,int command,int dump)
{
	struct nlmsghdr header={.nlmsg_len=NLMSG_HDRLEN+GENL_HDRLEN,.nlmsg_type=family,
		.nlmsg_flags=NLM_F_REQUEST|(dump?NLM_F_DUMP:NLM_F_ACK),.nlmsg_seq=++state->sequence,.nlmsg_pid=state->port};
	struct genlmsghdr generic={.cmd=command,.version=1};
	memset(message,0,sizeof(*message));memcpy(message->bytes,&header,sizeof(header));
	memcpy((unsigned char *)message->bytes+NLMSG_HDRLEN,&generic,sizeof(generic));message->length=header.nlmsg_len;message->header=1;
}
static int put_attribute(struct message *message,unsigned int type,const void *data,size_t size)
{
	struct nlattr header={.nla_type=type,.nla_len=NLA_HDRLEN+size};
	size_t total=NLA_ALIGN(NLA_HDRLEN+size);
	if (message->length>sizeof(message->bytes)||size>UINT16_MAX-NLA_HDRLEN||total>sizeof(message->bytes)-message->length) { errno=EMSGSIZE;return -1; }
	unsigned char *cursor=(unsigned char *)message->bytes+message->length;
	memset(cursor,0,total);memcpy(cursor,&header,sizeof(header));if(size)memcpy(cursor+NLA_HDRLEN,data,size);
	message->length+=total;if(message->header)((struct nlmsghdr *)message->bytes)->nlmsg_len=message->length;return 0;
}
static int put_u32(struct message *message,unsigned int type,uint32_t value)
{ return put_attribute(message,type,&value,sizeof(value)); }
static int wait_channel(struct channel_state *state,short events)
{
	for (;;) {
		int64_t now=channel_now();int ret;
		if (now<0) return -1;
		if (now>=state->deadline) { errno=ETIMEDOUT;return -1; }
		struct pollfd descriptor={state->socket,events,0};
		ret=poll(&descriptor,1,(int)(state->deadline-now));
		if (ret<0&&errno==EINTR)continue;
		if (ret<0)return -1;
		if (!ret) { errno=ETIMEDOUT;return -1; }
		if (descriptor.revents&events)return 0;
		errno=ECONNRESET;return -1;
	}
}
static int send_message(struct channel_state *state,const struct message *message)
{
	struct sockaddr_nl kernel={.nl_family=AF_NETLINK};
	for (;;) {
		ssize_t size;
		if (wait_channel(state,POLLOUT))return -1;
		size=sendto(state->socket,message->bytes,message->length,MSG_DONTWAIT|MSG_NOSIGNAL,(struct sockaddr *)&kernel,sizeof(kernel));
		if (size<0&&(errno==EAGAIN||errno==EINTR))continue;
		if (size==(ssize_t)message->length)return 0;
		if (size>=0)errno=EIO;
		return -1;
	}
}
static int resolve_reply(struct channel_state *state,const unsigned char *data,size_t length)
{
	struct attribute top[CTRL_ATTR_MAX+1];
	uint16_t family;
	if (attributes(data,length,top,CTRL_ATTR_MAX+1))return -1;
	if (!top[CTRL_ATTR_FAMILY_ID].data||top[CTRL_ATTR_FAMILY_ID].length!=2)return malformed();
	memcpy(&family,top[CTRL_ATTR_FAMILY_ID].data,2);
	if (family<GENL_ID_CTRL||!string_is(top[CTRL_ATTR_FAMILY_NAME],state->resolve_name))return malformed();
	state->family=family;
	if (top[CTRL_ATTR_MCAST_GROUPS].data) {
		struct attribute groups[256];
		if (attributes(top[CTRL_ATTR_MCAST_GROUPS].data,top[CTRL_ATTR_MCAST_GROUPS].length,groups,256))return -1;
		for (unsigned int i=0;i<256;i++)if(groups[i].data) {
			struct attribute group[CTRL_ATTR_MCAST_GRP_MAX+1];uint32_t id;
			if (attributes(groups[i].data,groups[i].length,group,CTRL_ATTR_MCAST_GRP_MAX+1))return -1;
			if (string_is(group[CTRL_ATTR_MCAST_GRP_NAME],"scan")) {
				if (u32_value(group[CTRL_ATTR_MCAST_GRP_ID],&id)||!id||id>INT_MAX)return malformed();
				state->group=id;
			}
		}
	}
	return 0;
}
static int interface_reply(struct channel_state *state,const unsigned char *data,size_t length)
{
	struct attribute top[NL80211_ATTR_MAX+1];uint32_t index,type;
	if (attributes(data,length,top,NL80211_ATTR_MAX+1)||u32_value(top[NL80211_ATTR_IFINDEX],&index)||
	    u32_value(top[NL80211_ATTR_IFTYPE],&type)||u32_value(top[NL80211_ATTR_WIPHY],&state->wiphy))return -1;
	if (index!=(unsigned int)state->ifindex)return malformed();
	if (type!=NL80211_IFTYPE_STATION&&type!=NL80211_IFTYPE_AP) { errno=EOPNOTSUPP;return -1; }
	state->iftype=type;return 0;
}
static int frequency_reply(struct channel_state *state,struct attribute block)
{
	struct attribute values[NL80211_FREQUENCY_ATTR_MAX+1];uint32_t frequency;
	if (attributes(block.data,block.length,values,NL80211_FREQUENCY_ATTR_MAX+1)||u32_value(values[NL80211_FREQUENCY_ATTR_FREQ],&frequency))return -1;
	if (frequency<2412||frequency>2472||(frequency-2412)%5)return 0;
	struct frequency *entry=&state->frequencies[(frequency-2412)/5];
	entry->seen=1;
	const unsigned int forbidden[]={NL80211_FREQUENCY_ATTR_NO_IR,NL80211_FREQUENCY_ATTR_RADAR,
		NL80211_FREQUENCY_ATTR_NO_20MHZ,NL80211_FREQUENCY_ATTR_INDOOR_ONLY};
	int value=flag_value(values[NL80211_FREQUENCY_ATTR_DISABLED]);if(value<0)return -1;entry->disabled|=value;
	for(unsigned int i=0;i<sizeof(forbidden)/sizeof(*forbidden);i++) {
		value=flag_value(values[forbidden[i]]);if(value<0)return -1;entry->forbidden|=value;
	}
	return 0;
}
static int wiphy_reply(struct channel_state *state,const unsigned char *data,size_t length)
{
	struct attribute top[NL80211_ATTR_MAX+1];uint32_t wiphy;
	if (attributes(data,length,top,NL80211_ATTR_MAX+1)||u32_value(top[NL80211_ATTR_WIPHY],&wiphy))return -1;
	if(wiphy!=state->wiphy)return 0;
	if(top[NL80211_ATTR_SUPPORTED_IFTYPES].data) {
		struct attribute types[NL80211_IFTYPE_MAX+1];
		if(attributes(top[NL80211_ATTR_SUPPORTED_IFTYPES].data,top[NL80211_ATTR_SUPPORTED_IFTYPES].length,types,NL80211_IFTYPE_MAX+1))return -1;
		int supported=flag_value(types[NL80211_IFTYPE_AP]);if(supported<0)return -1;state->ap_supported|=supported;
	}
	if(top[NL80211_ATTR_WIPHY_BANDS].data) {
		struct attribute bands[NUM_NL80211_BANDS+1];
		if(attributes(top[NL80211_ATTR_WIPHY_BANDS].data,top[NL80211_ATTR_WIPHY_BANDS].length,bands,NUM_NL80211_BANDS+1))return -1;
		/* Band and frequency list indices start at zero, unlike the attribute
		 * enums themselves. Keep every nested element, including index zero. */
		const unsigned char *cursor=top[NL80211_ATTR_WIPHY_BANDS].data;size_t remaining=top[NL80211_ATTR_WIPHY_BANDS].length;
		while(remaining) {
			struct nlattr header;memcpy(&header,cursor,sizeof(header));
			struct attribute band[NL80211_BAND_ATTR_MAX+1];
			if(attributes(cursor+NLA_HDRLEN,header.nla_len-NLA_HDRLEN,band,NL80211_BAND_ATTR_MAX+1))return -1;
			if(band[NL80211_BAND_ATTR_FREQS].data) {
				struct attribute frequencies[256];
				if(attributes(band[NL80211_BAND_ATTR_FREQS].data,band[NL80211_BAND_ATTR_FREQS].length,frequencies,256))return -1;
				for(unsigned int i=0;i<256;i++)if(frequencies[i].data&&frequency_reply(state,frequencies[i]))return -1;
			}
			size_t size=NLA_ALIGN(header.nla_len);cursor+=size;remaining-=size;
		}
	}
	return 0;
}
static int bss_reply(struct channel_state *state,const unsigned char *data,size_t length)
{
	struct attribute top[NL80211_ATTR_MAX+1],bss[NL80211_BSS_MAX+1];uint32_t frequency,age,index;
	uint64_t now,seen;int32_t dbm;unsigned int weight=1;
	if(attributes(data,length,top,NL80211_ATTR_MAX+1)||u32_value(top[NL80211_ATTR_IFINDEX],&index))return -1;
	if(index!=(unsigned int)state->ifindex)return malformed();
	if(!top[NL80211_ATTR_BSS].data)return malformed();
	if(attributes(top[NL80211_ATTR_BSS].data,top[NL80211_ATTR_BSS].length,bss,NL80211_BSS_MAX+1)||
	   u32_value(bss[NL80211_BSS_FREQUENCY],&frequency))return -1;
	if(!bss[NL80211_BSS_BSSID].data||bss[NL80211_BSS_BSSID].length!=6)return malformed();
	if(!((frequency>=2412&&frequency<=2472&&(frequency-2412)%5==0)||frequency==2484))return 0;
	if(boot_now(&now))return -1;
	if(bss[NL80211_BSS_LAST_SEEN_BOOTTIME].data) {
		if(bss[NL80211_BSS_LAST_SEEN_BOOTTIME].length!=8)return malformed();
		memcpy(&seen,bss[NL80211_BSS_LAST_SEEN_BOOTTIME].data,8);
		if(seen) {
			if(seen+250000000<state->scan_start||seen>now+250000000)return 0;
			goto fresh;
		}
	}
	if(!bss[NL80211_BSS_SEEN_MS_AGO].data)return 0;
	if(u32_value(bss[NL80211_BSS_SEEN_MS_AGO],&age))return -1;
	if(now<state->scan_start||(uint64_t)age>(now-state->scan_start)/1000000+250)return 0;
fresh:
	if(bss[NL80211_BSS_SIGNAL_MBM].data) {
		uint32_t bits;if(u32_value(bss[NL80211_BSS_SIGNAL_MBM],&bits))return -1;memcpy(&dbm,&bits,4);
		dbm/=100;if(dbm<-100)dbm=-100;if(dbm>-20)dbm=-20;weight=101+dbm;
	} else if(bss[NL80211_BSS_SIGNAL_UNSPEC].data) {
		if(bss[NL80211_BSS_SIGNAL_UNSPEC].length!=1||bss[NL80211_BSS_SIGNAL_UNSPEC].data[0]>100)return malformed();
		weight=1+bss[NL80211_BSS_SIGNAL_UNSPEC].data[0];
	}
	for(unsigned int i=0;i<state->bss_count;i++)if(state->bss[i].frequency==frequency&&!memcmp(state->bss[i].address,bss[NL80211_BSS_BSSID].data,6)) {
		if(weight>state->bss[i].weight)state->bss[i].weight=weight;return 0;
	}
	if(state->bss_count==MAX_BSS) { errno=E2BIG;return -1; }
	struct observed_bss *entry=&state->bss[state->bss_count++];memcpy(entry->address,bss[NL80211_BSS_BSSID].data,6);entry->frequency=frequency;entry->weight=weight;return 0;
}
static int scan_event(struct channel_state *state,const unsigned char *data,size_t length,int command)
{
	struct attribute top[NL80211_ATTR_MAX+1];uint32_t index;
	if(command!=NL80211_CMD_NEW_SCAN_RESULTS&&command!=NL80211_CMD_SCAN_ABORTED)return 0;
	if(attributes(data,length,top,NL80211_ATTR_MAX+1)||u32_value(top[NL80211_ATTR_IFINDEX],&index))return -1;
	if(index==(unsigned int)state->ifindex)state->scan_event=command==NL80211_CMD_NEW_SCAN_RESULTS?1:-1;
	return 0;
}
typedef int (*reply_fn)(struct channel_state *,const unsigned char *,size_t);
static int receive_messages(struct channel_state *state,int family,int command,reply_fn handler)
{
	struct sockaddr_nl sender={0};struct iovec vector={state->receive,sizeof(state->receive)};
	struct msghdr message={.msg_name=&sender,.msg_namelen=sizeof(sender),.msg_iov=&vector,.msg_iovlen=1};
	ssize_t size=recvmsg(state->socket,&message,MSG_DONTWAIT|MSG_TRUNC);
	if(size<0) return errno==EAGAIN||errno==EINTR?1:-1;
	if(!size)return malformed();
	if((message.msg_flags&MSG_TRUNC)||(size_t)size>sizeof(state->receive)) { errno=EMSGSIZE;return -1; }
	if(message.msg_namelen!=sizeof(sender)||sender.nl_family!=AF_NETLINK||sender.nl_pid)return malformed();
	const unsigned char *cursor=state->receive;size_t remaining=size;
	while(remaining) {
		struct nlmsghdr header;
		if(remaining<NLMSG_HDRLEN)return malformed();memcpy(&header,cursor,sizeof(header));
		if(header.nlmsg_len<NLMSG_HDRLEN||header.nlmsg_len>remaining||NLMSG_ALIGN(header.nlmsg_len)>remaining)return malformed();
		const unsigned char *data=cursor+NLMSG_HDRLEN;size_t length=header.nlmsg_len-NLMSG_HDRLEN;
		if(header.nlmsg_type==NLMSG_OVERRUN) { errno=ENOBUFS;return -1; }
		if(header.nlmsg_seq==state->sequence) {
			if(header.nlmsg_flags&NLM_F_DUMP_INTR) { errno=EAGAIN;return -1; }
			if(header.nlmsg_type==NLMSG_ERROR) {
				struct nlmsgerr error;if(length<sizeof(error))return malformed();memcpy(&error,data,sizeof(error));
				if(error.error>0||error.error< -4095)return malformed();
				if(error.error) { errno=-error.error;return -1; }state->ack=1;
			} else if(header.nlmsg_type==NLMSG_DONE) {
				int error=0;if(length&&length<sizeof(error))return malformed();if(length)memcpy(&error,data,sizeof(error));
				if(error>0||error< -4095)return malformed();if(error) { errno=-error;return -1; }state->done=1;
			} else if(header.nlmsg_type==family) {
				struct genlmsghdr generic;if(length<GENL_HDRLEN)return malformed();memcpy(&generic,data,sizeof(generic));
				if(generic.cmd!=command||!handler)return malformed();
				if(handler(state,data+GENL_HDRLEN,length-GENL_HDRLEN))return -1;state->data=1;
			} else if(header.nlmsg_type!=NLMSG_NOOP)return malformed();
		} else if(!header.nlmsg_seq&&header.nlmsg_type==state->family) {
			struct genlmsghdr generic;if(length<GENL_HDRLEN)return malformed();memcpy(&generic,data,sizeof(generic));
			if(scan_event(state,data+GENL_HDRLEN,length-GENL_HDRLEN,generic.cmd))return -1;
		}
		size_t consumed=NLMSG_ALIGN(header.nlmsg_len);cursor+=consumed;remaining-=consumed;
	}
	return 0;
}
static int exchange(struct channel_state *state,struct message *message,int family,int reply,reply_fn handler,int dump)
{
	state->ack=state->done=state->data=0;
	if(send_message(state,message))return -1;
	while(dump?!state->done:!(state->ack&&(!handler||state->data))) {
		if(wait_channel(state,POLLIN))return -1;
		if(receive_messages(state,family,reply,handler)<0)return -1;
	}
	return 0;
}
static int resolve_family(struct channel_state *state,const char *name)
{
	state->resolve_name=name;
	struct message message;begin_message(state,&message,GENL_ID_CTRL,CTRL_CMD_GETFAMILY,0);
	if(put_attribute(&message,CTRL_ATTR_FAMILY_NAME,name,strlen(name)+1))return -1;
	return exchange(state,&message,GENL_ID_CTRL,CTRL_CMD_NEWFAMILY,resolve_reply,0);
}
static int get_interface(struct channel_state *state)
{
	struct message message;begin_message(state,&message,state->family,NL80211_CMD_GET_INTERFACE,0);
	if(put_u32(&message,NL80211_ATTR_IFINDEX,state->ifindex))return -1;
	return exchange(state,&message,state->family,NL80211_CMD_NEW_INTERFACE,interface_reply,0);
}
static int set_type(struct channel_state *state,unsigned int type)
{
	struct message message;begin_message(state,&message,state->family,NL80211_CMD_SET_INTERFACE,0);
	if(put_u32(&message,NL80211_ATTR_IFINDEX,state->ifindex)||put_u32(&message,NL80211_ATTR_IFTYPE,type))return -1;
	return exchange(state,&message,state->family,0,NULL,0);
}
static int get_frequencies(struct channel_state *state)
{
	struct message message;memset(state->frequencies,0,sizeof(state->frequencies));state->ap_supported=0;
	begin_message(state,&message,state->family,NL80211_CMD_GET_WIPHY,1);
	if(put_u32(&message,NL80211_ATTR_WIPHY,state->wiphy)||put_attribute(&message,NL80211_ATTR_SPLIT_WIPHY_DUMP,NULL,0))return -1;
	if(exchange(state,&message,state->family,NL80211_CMD_NEW_WIPHY,wiphy_reply,1))return -1;
	if(!state->ap_supported) { errno=EOPNOTSUPP;return -1; }
	for(unsigned int i=0;i<CHANNELS;i++)if(state->frequencies[i].seen&&!state->frequencies[i].disabled&&!state->frequencies[i].forbidden)return 0;
	errno=ENETUNREACH;return -1;
}
static int scan_channels(struct channel_state *state)
{
	struct message message,frequencies={0};unsigned int count=0;
	for(unsigned int i=0;i<CHANNELS;i++)if(state->frequencies[i].seen&&!state->frequencies[i].disabled)
		if(put_u32(&frequencies,++count,2412+i*5))return -1;
	if(!count) { errno=ENETUNREACH;return -1; }
	state->scan_event=0;if(boot_now(&state->scan_start))return -1;
	begin_message(state,&message,state->family,NL80211_CMD_TRIGGER_SCAN,0);
	/* No SSID list: passive scan; the core/driver retain regulatory policy. */
	if(put_u32(&message,NL80211_ATTR_IFINDEX,state->ifindex)||put_u32(&message,NL80211_ATTR_SCAN_FLAGS,NL80211_SCAN_FLAG_FLUSH)||
	   put_attribute(&message,NL80211_ATTR_SCAN_FREQUENCIES|NLA_F_NESTED,frequencies.bytes,frequencies.length))return -1;
	if(exchange(state,&message,state->family,0,NULL,0))return -1;
	while(!state->scan_event) {
		if(wait_channel(state,POLLIN))return -1;
		if(receive_messages(state,0,0,NULL)<0)return -1;
	}
	if(state->scan_event<0) { errno=ECANCELED;return -1; }
	begin_message(state,&message,state->family,NL80211_CMD_GET_SCAN,1);
	if(put_u32(&message,NL80211_ATTR_IFINDEX,state->ifindex))return -1;
	return exchange(state,&message,state->family,NL80211_CMD_NEW_SCAN_RESULTS,bss_reply,1);
}
static unsigned int choose_channel(struct channel_state *state)
{
	static const unsigned int preference[]={6,1,11,2,3,4,5,7,8,9,10,12,13};
	uint32_t best=UINT32_MAX;unsigned int selected=0;
	for(unsigned int i=0;i<CHANNELS;i++) {
		unsigned int channel=preference[i];struct frequency *frequency=&state->frequencies[channel-1];uint32_t score=0;
		if(!frequency->seen||frequency->disabled||frequency->forbidden)continue;
		for(unsigned int j=0;j<state->bss_count;j++) {
			int distance=(int)state->bss[j].frequency-(2407+(int)channel*5);if(distance<0)distance=-distance;
			if(distance<25)score+=(25-distance)*state->bss[j].weight;
		}
		if(score<best) { best=score;selected=channel; }
	}
	return selected;
}
static int open_netlink(struct channel_state *state)
{
	struct sockaddr_nl local={.nl_family=AF_NETLINK};socklen_t length=sizeof(local);int buffer=1024*1024;
	state->socket=socket(AF_NETLINK,SOCK_RAW|SOCK_NONBLOCK|SOCK_CLOEXEC,NETLINK_GENERIC);if(state->socket<0)return -1;
	if(bind(state->socket,(struct sockaddr *)&local,sizeof(local))||getsockname(state->socket,(struct sockaddr *)&local,&length))return -1;
	if(length!=sizeof(local)||local.nl_family!=AF_NETLINK||!local.nl_pid)return malformed();
	state->port=local.nl_pid;
	return setsockopt(state->socket,SOL_SOCKET,SO_RCVBUF,&buffer,sizeof(buffer));
}
int cnc_wifi_select_ap_channel(const char *interface,unsigned int timeout_ms,struct cnc_wifi_channel_result *result)
{
	struct channel_state *state;
	struct ifreq request={0};
	int ret=-1,saved_errno=0,scan_error=0,changed_type=0,raised=0;
	int64_t now;
	if(result)memset(result,0,sizeof(*result));
	if(!interface||!*interface||strlen(interface)>=IFNAMSIZ||!timeout_ms||timeout_ms>30000||!result) { errno=EINVAL;return -1; }
	now=channel_now();if(now<0)return -1;
	state=calloc(1,sizeof(*state));if(!state)return -1;state->socket=state->if_socket=-1;state->deadline=now+timeout_ms;
	state->if_socket=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);if(state->if_socket<0)goto out;
	strcpy(request.ifr_name,interface);
	if(ioctl(state->if_socket,SIOCGIFINDEX,&request))goto out;state->ifindex=request.ifr_ifindex;
	if(state->ifindex<=0) { errno=ENODEV;goto out; }
	if(ioctl(state->if_socket,SIOCGIFFLAGS,&request))goto out;state->flags=request.ifr_flags;
	if(state->flags&IFF_UP) { errno=EBUSY;goto out; }
	if(open_netlink(state)||resolve_family(state,"nl80211")||get_interface(state)||get_frequencies(state))goto out;
	if(!state->group) { errno=EOPNOTSUPP;goto out; }
	if(setsockopt(state->socket,SOL_NETLINK,NETLINK_ADD_MEMBERSHIP,&state->group,sizeof(state->group)))goto out;
	if(state->iftype!=NL80211_IFTYPE_STATION) { changed_type=1;if(set_type(state,NL80211_IFTYPE_STATION))goto out; }
	request.ifr_flags=state->flags|IFF_UP;raised=1;if(ioctl(state->if_socket,SIOCSIFFLAGS,&request))goto out;
	if(scan_channels(state))scan_error=errno;
	/* Bringing the owned interface down also ends an unfinished scan before
	 * hostapd changes its type. Cleanup has its own bounded exchange budget. */
	saved_errno=scan_error;
	now=channel_now();if(now<0)goto out;state->deadline=now+2000;
	request.ifr_flags=state->flags;if(ioctl(state->if_socket,SIOCSIFFLAGS,&request))goto out;raised=0;
	if(changed_type) { if(set_type(state,state->iftype))goto out;changed_type=0; }
	if(scan_error&&scan_error!=EBUSY&&scan_error!=EOPNOTSUPP&&scan_error!=ETIMEDOUT&&scan_error!=ECANCELED) { errno=scan_error;goto out; }
	if(get_frequencies(state))goto out;
	if(scan_error)state->bss_count=0;
	result->channel=choose_channel(state);
	if(!result->channel) { errno=ENETUNREACH;goto out; }
	result->fresh_bss=state->bss_count;result->scan_completed=!scan_error;result->scan_error=scan_error;ret=0;
out:
	saved_errno=errno;
	if(raised) { request.ifr_flags=state->flags;if(ioctl(state->if_socket,SIOCSIFFLAGS,&request))saved_errno=errno; }
	if(changed_type) {
		now=channel_now();if(now>=0) { state->deadline=now+2000;if(set_type(state,state->iftype))saved_errno=errno; }
	}
	if(state->socket>=0)close(state->socket);if(state->if_socket>=0)close(state->if_socket);
	if(ret)memset(result,0,sizeof(*result));free(state);errno=saved_errno;return ret;
}
