// SPDX-License-Identifier: GPL-2.0-only
/* Full production scanner over actual Unix datagrams. The peer emits explicit
 * kernel-protocol fixtures; netdev/type/peer identity are substitutes, no RF. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#define BIT(n) (1U << (n))
struct fixture {
 pthread_mutex_t lock;pthread_t thread;int started,client,peer,cancel[2],if_fd;
 short flags;unsigned int type,initial_type;
 unsigned int disabled,forbidden,late_forbidden;int forbid_attribute;
 int no_ap,no_group,bad_family,bad_frequency,other_phy,ack_first,early_event,foreign_event,silent_scan,aborted,scan_error;
 int bad_sender,oversized,interrupted,no_data,no_ack,storm,bad_index,done_error,scan_interrupted,wrong_sequence,up_error,down_error,down_always,type_error,restore_error,restore_always;
 int calls,fail_at,wiphy_queries,triggered,dumped,set_types,raised,lowered,scan_frequencies;
 int bss_rows,stale,missing_time,boot_stamp,duplicate,weak,signal_unspec;
};
static struct fixture f;
static int failure(void) { if(f.fail_at&&++f.calls==f.fail_at) { errno=EIO;return 1; } return 0; }
static void *allocate(size_t n,size_t s) { return failure()?NULL:calloc(n,s); }
static void *serve_channel(void *);
static int channel_socket(int domain,int type,int protocol)
{
 if(failure())return -1;
 if(domain==AF_INET) { assert(type==(SOCK_DGRAM|SOCK_CLOEXEC)&&!protocol); return f.if_fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0); }
 assert(domain==AF_NETLINK&&type==(SOCK_RAW|SOCK_NONBLOCK|SOCK_CLOEXEC)&&protocol==NETLINK_GENERIC);
 int pair[2];assert(!socketpair(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0,pair));f.client=pair[0];f.peer=pair[1];
 assert(!pthread_create(&f.thread,NULL,serve_channel,NULL));f.started=1;return f.client;
}
static int channel_bind(int fd,const struct sockaddr *address,socklen_t length)
{ assert(fd==f.client&&length==sizeof(struct sockaddr_nl)&&address->sa_family==AF_NETLINK);return failure()?-1:0; }
static int channel_name(int fd,struct sockaddr *address,socklen_t *length)
{ assert(fd==f.client&&*length==sizeof(struct sockaddr_nl));if(failure())return -1;struct sockaddr_nl local={.nl_family=AF_NETLINK,.nl_pid=6000};memcpy(address,&local,sizeof(local));*length=sizeof(local);return 0; }
static int channel_option(int fd,int level,int option,const void *value,socklen_t size)
{
 assert(fd==f.client&&size==sizeof(int));
 if(level==SOL_NETLINK)assert(option==NETLINK_ADD_MEMBERSHIP&&*(const int *)value==7);
 else assert(level==SOL_SOCKET&&option==SO_RCVBUF);
 return failure()?-1:0;
}
static int channel_ioctl(int fd,unsigned long operation,...)
{
 assert(fd==f.if_fd);if(failure())return -1;
 va_list arguments;va_start(arguments,operation);struct ifreq *request=va_arg(arguments,struct ifreq *);va_end(arguments);
 assert(!strcmp(request->ifr_name,"wlan1"));
 if(operation==SIOCGIFINDEX)request->ifr_ifindex=17;
 else if(operation==SIOCGIFFLAGS)request->ifr_flags=f.flags;
 else {
  assert(operation==SIOCSIFFLAGS);
  if(request->ifr_flags&IFF_UP) { f.raised++;if(f.up_error) { errno=EIO;return -1; } }
  else { f.lowered++;if(f.down_always||(f.down_error&&f.lowered==1)) { errno=EIO;return -1; } }
  f.flags=request->ifr_flags;
 }
 return 0;
}
static ssize_t channel_send(int fd,const void *buffer,size_t length,int flags,const struct sockaddr *address,socklen_t size)
{ assert(fd==f.client&&size==sizeof(struct sockaddr_nl)&&address->sa_family==AF_NETLINK);if(failure())return -1;return send(fd,buffer,length,flags); }
static ssize_t channel_receive(int fd,struct msghdr *message,int flags)
{
 assert(fd==f.client);if(failure())return -1;ssize_t ret=recvmsg(fd,message,flags);
 if(ret>=0) { struct sockaddr_nl sender={.nl_family=AF_NETLINK,.nl_pid=f.bad_sender?77:0};assert(message->msg_namelen<=sizeof(sender));memcpy(message->msg_name,&sender,sizeof(sender));message->msg_namelen=sizeof(sender); }
 return ret;
}
#define calloc allocate
#define socket channel_socket
#define bind channel_bind
#define getsockname channel_name
#define setsockopt channel_option
#define ioctl channel_ioctl
#define sendto channel_send
#define recvmsg channel_receive
#include "wifi-channel.c"
#undef calloc
#undef socket
#undef bind
#undef getsockname
#undef setsockopt
#undef ioctl
#undef sendto
#undef recvmsg
static void emit(const void *data,size_t length)
{
 for(;;) {
  ssize_t n=send(f.peer,data,length,MSG_DONTWAIT|MSG_NOSIGNAL);if(n==(ssize_t)length)return;
  if(n<0&&(errno==EAGAIN||errno==EINTR)) { struct pollfd p={f.peer,POLLOUT,0};if(poll(&p,1,1000)>0)continue; }
  return;
 }
}
static void response(struct message *message,const struct nlmsghdr *request,int command)
{
 struct channel_state state={.sequence=request->nlmsg_seq-1,.port=6000};begin_message(&state,message,request->nlmsg_type,command,0);
 ((struct nlmsghdr *)message->bytes)->nlmsg_flags=0;if(f.wrong_sequence)((struct nlmsghdr *)message->bytes)->nlmsg_seq++;
}
static void acknowledge(const struct nlmsghdr *request,int error)
{
 struct { struct nlmsghdr header;struct nlmsgerr error; } message={.header={.nlmsg_len=NLMSG_HDRLEN+sizeof(struct nlmsgerr),.nlmsg_type=NLMSG_ERROR,.nlmsg_seq=request->nlmsg_seq},.error={.error=-error,.msg=*request}};
 if(f.wrong_sequence)message.header.nlmsg_seq++;emit(&message,sizeof(message));
}
static void done(const struct nlmsghdr *request,int interrupted)
{
 struct { struct nlmsghdr header;int error; } message={.header={.nlmsg_len=NLMSG_HDRLEN+4,.nlmsg_type=NLMSG_DONE,.nlmsg_seq=request->nlmsg_seq,.nlmsg_flags=interrupted?NLM_F_DUMP_INTR:0}};
 emit(&message,sizeof(message));
}
static void event(int command,int index)
{
 struct nlmsghdr request={.nlmsg_type=42,.nlmsg_seq=1};struct message message;response(&message,&request,command);((struct nlmsghdr *)message.bytes)->nlmsg_seq=0;
 assert(!put_u32(&message,NL80211_ATTR_IFINDEX,index));emit(message.bytes,message.length);
}
static void family_reply(const struct nlmsghdr *request)
{
 struct message message,groups={0},group={0};uint16_t id=42;response(&message,request,CTRL_CMD_NEWFAMILY);
 assert(!put_attribute(&message,CTRL_ATTR_FAMILY_ID,&id,2));const char *name=f.bad_family?"wrong":"nl80211";
 assert(!put_attribute(&message,CTRL_ATTR_FAMILY_NAME,name,strlen(name)+1));
 if(!f.no_group) {
  assert(!put_attribute(&group,CTRL_ATTR_MCAST_GRP_NAME,"scan",5)&&!put_u32(&group,CTRL_ATTR_MCAST_GRP_ID,7));
  assert(!put_attribute(&groups,0|NLA_F_NESTED,group.bytes,group.length));assert(!put_attribute(&message,CTRL_ATTR_MCAST_GROUPS|NLA_F_NESTED,groups.bytes,groups.length));
 }
 if(f.ack_first&&!f.no_ack)acknowledge(request,0);
 if(f.oversized) { unsigned char *large=calloc(65537,1);assert(large);emit(large,65537);free(large); }
 else if(!f.no_data)emit(message.bytes,message.length);
 if(!f.ack_first&&!f.no_ack)acknowledge(request,0);
 if(f.storm) {
  struct nlmsghdr old=*request;old.nlmsg_seq+=100;
  for(int i=0;i<5000;i++) { struct pollfd stopped={f.cancel[0],POLLIN,0};if(poll(&stopped,1,0)>0)break;acknowledge(&old,0);usleep(1000); }
 }
}
static void wiphy_dump(const struct nlmsghdr *request)
{
 f.wiphy_queries++;
 struct message message,types={0};response(&message,request,NL80211_CMD_NEW_WIPHY);
 assert(!put_u32(&message,NL80211_ATTR_WIPHY,4));if(!f.no_ap)assert(!put_attribute(&types,NL80211_IFTYPE_AP,NULL,0));
 assert(!put_attribute(&message,NL80211_ATTR_SUPPORTED_IFTYPES|NLA_F_NESTED,types.bytes,types.length));emit(message.bytes,message.length);
 for(unsigned int i=0;i<13;i++) {
  struct message frequency={0},frequencies={0},band={0},bands={0};response(&message,request,NL80211_CMD_NEW_WIPHY);
  assert(!put_u32(&message,NL80211_ATTR_WIPHY,f.other_phy?9:4));
  uint32_t value=2412+i*5;
  assert(!put_attribute(&frequency,NL80211_FREQUENCY_ATTR_FREQ,&value,f.bad_frequency?2:4));
  if(f.disabled&BIT(i))assert(!put_attribute(&frequency,NL80211_FREQUENCY_ATTR_DISABLED,NULL,0));
  if((f.forbidden|(f.wiphy_queries>1?f.late_forbidden:0))&BIT(i))assert(!put_attribute(&frequency,f.forbid_attribute,NULL,0));
  assert(!put_attribute(&frequencies,i|NLA_F_NESTED,frequency.bytes,frequency.length));
  assert(!put_attribute(&band,NL80211_BAND_ATTR_FREQS|NLA_F_NESTED,frequencies.bytes,frequencies.length));
  assert(!put_attribute(&bands,0|NLA_F_NESTED,band.bytes,band.length));
  assert(!put_attribute(&message,NL80211_ATTR_WIPHY_BANDS|NLA_F_NESTED,bands.bytes,bands.length));emit(message.bytes,message.length);
 }
 if(f.done_error) {
  struct { struct nlmsghdr header;int error; } finish={.header={.nlmsg_len=NLMSG_HDRLEN+4,.nlmsg_type=NLMSG_DONE,.nlmsg_seq=request->nlmsg_seq},.error=-EIO};emit(&finish,sizeof(finish));
 } else done(request,f.interrupted);
}
static void scan_dump(const struct nlmsghdr *request)
{
 f.dumped++;
 for(int i=0;i<f.bss_rows;i++) {
  struct message message,bss={0};response(&message,request,NL80211_CMD_NEW_SCAN_RESULTS);assert(!put_u32(&message,NL80211_ATTR_IFINDEX,17));
  unsigned char address[6]={2,0,0,0,(unsigned char)(i>>8),(unsigned char)i};if(f.duplicate)address[4]=address[5]=0;
  assert(!put_attribute(&bss,NL80211_BSS_BSSID,address,6)&&!put_u32(&bss,NL80211_BSS_FREQUENCY,2437));
  if(!f.missing_time) {
   if(f.boot_stamp) { uint64_t value;assert(!boot_now(&value));if(f.stale)value-=10000000000ULL;assert(!put_attribute(&bss,NL80211_BSS_LAST_SEEN_BOOTTIME,&value,8)); }
   else assert(!put_u32(&bss,NL80211_BSS_SEEN_MS_AGO,f.stale?60000:0));
  }
  if(f.signal_unspec) { unsigned char value=80;assert(!put_attribute(&bss,NL80211_BSS_SIGNAL_UNSPEC,&value,1)); }
  else assert(!put_u32(&bss,NL80211_BSS_SIGNAL_MBM,(uint32_t)(f.weak?-9500:-2500)));
  assert(!put_attribute(&message,NL80211_ATTR_BSS|NLA_F_NESTED,bss.bytes,bss.length));emit(message.bytes,message.length);
 }
 done(request,f.scan_interrupted);
}
static void *serve_channel(void *unused)
{
 (void)unused;
 for(;;) {
  struct pollfd p[2]={{f.peer,POLLIN,0},{f.cancel[0],POLLIN,0}};int ret=poll(p,2,-1);if(ret<0&&errno==EINTR)continue;assert(ret>0);if(p[1].revents)return NULL;
  unsigned char bytes[1024];ssize_t size=recv(f.peer,bytes,sizeof(bytes),0);if(size<0&&errno==EAGAIN)continue;assert(size>=(ssize_t)(NLMSG_HDRLEN+GENL_HDRLEN));
  struct nlmsghdr request;struct genlmsghdr generic;memcpy(&request,bytes,sizeof(request));memcpy(&generic,bytes+NLMSG_HDRLEN,sizeof(generic));
  struct attribute attrs[NL80211_ATTR_MAX+1];assert(!attributes(bytes+NLMSG_HDRLEN+GENL_HDRLEN,size-NLMSG_HDRLEN-GENL_HDRLEN,attrs,NL80211_ATTR_MAX+1));
  pthread_mutex_lock(&f.lock);
  if(request.nlmsg_type==GENL_ID_CTRL)family_reply(&request);
  else if(generic.cmd==NL80211_CMD_GET_INTERFACE) {
   struct message message;response(&message,&request,NL80211_CMD_NEW_INTERFACE);assert(!put_u32(&message,NL80211_ATTR_IFINDEX,f.bad_index?18:17)&&!put_u32(&message,NL80211_ATTR_IFTYPE,f.type)&&!put_u32(&message,NL80211_ATTR_WIPHY,4));emit(message.bytes,message.length);acknowledge(&request,0);
  } else if(generic.cmd==NL80211_CMD_GET_WIPHY) {
   uint32_t phy;assert(!u32_value(attrs[NL80211_ATTR_WIPHY],&phy)&&phy==4&&attrs[NL80211_ATTR_SPLIT_WIPHY_DUMP].data&&(request.nlmsg_flags&NLM_F_DUMP));wiphy_dump(&request);
  } else if(generic.cmd==NL80211_CMD_SET_INTERFACE) {
   uint32_t type;assert(!u32_value(attrs[NL80211_ATTR_IFTYPE],&type));f.set_types++;
   int error=(type==NL80211_IFTYPE_STATION&&f.type_error)||(type==f.initial_type&&(f.restore_always||(f.restore_error&&f.set_types==2)));
   if(!error)f.type=type;acknowledge(&request,error?EIO:0);
  } else if(generic.cmd==NL80211_CMD_TRIGGER_SCAN) {
   uint32_t index,flags;assert(!u32_value(attrs[NL80211_ATTR_IFINDEX],&index)&&index==17);
   assert(!u32_value(attrs[NL80211_ATTR_SCAN_FLAGS],&flags)&&flags==NL80211_SCAN_FLAG_FLUSH&&!attrs[NL80211_ATTR_SCAN_SSIDS].data);
   assert(f.flags&IFF_UP);assert(f.type==NL80211_IFTYPE_STATION);f.triggered++;
   struct attribute frequencies[32];assert(!attributes(attrs[NL80211_ATTR_SCAN_FREQUENCIES].data,attrs[NL80211_ATTR_SCAN_FREQUENCIES].length,frequencies,32));
   for(unsigned int i=1;i<32;i++)if(frequencies[i].data) { uint32_t value;assert(!u32_value(frequencies[i],&value)&&value>=2412&&value<=2472);assert(!(f.disabled&BIT((value-2412)/5)));f.scan_frequencies++; }
   if(f.scan_error)acknowledge(&request,f.scan_error);
   else {
    if(f.foreign_event)event(NL80211_CMD_NEW_SCAN_RESULTS,18);
    if(f.early_event&&!f.silent_scan)event(f.aborted?NL80211_CMD_SCAN_ABORTED:NL80211_CMD_NEW_SCAN_RESULTS,17);
    acknowledge(&request,0);
    if(!f.early_event&&!f.silent_scan)event(f.aborted?NL80211_CMD_SCAN_ABORTED:NL80211_CMD_NEW_SCAN_RESULTS,17);
   }
  } else if(generic.cmd==NL80211_CMD_GET_SCAN)scan_dump(&request);
  else assert(!"unexpected command");
  pthread_mutex_unlock(&f.lock);
 }
}
static int descriptors(void)
{ DIR *d=opendir("/proc/self/fd");assert(d);int n=0;struct dirent *entry;while((entry=readdir(d)))if(*entry->d_name!='.')n++;assert(!closedir(d));return n; }
static void start(void)
{
 memset(&f,0,sizeof(f));f.client=f.peer=f.if_fd=-1;f.initial_type=f.type=NL80211_IFTYPE_STATION;f.flags=IFF_BROADCAST;
 f.forbid_attribute=NL80211_FREQUENCY_ATTR_NO_IR;f.bss_rows=1;assert(!pthread_mutex_init(&f.lock,NULL));assert(!pipe2(f.cancel,O_NONBLOCK|O_CLOEXEC));
}
static void finish(void)
{
 assert(write(f.cancel[1],"x",1)==1);if(f.started)assert(!pthread_join(f.thread,NULL));
 if(f.peer>=0)close(f.peer);close(f.cancel[0]);close(f.cancel[1]);pthread_mutex_destroy(&f.lock);
}
static int choose(struct cnc_wifi_channel_result *result,unsigned int timeout)
{ return cnc_wifi_select_ap_channel("wlan1",timeout,result); }
static int components(void)
{
 int cases=0;struct message attrs={0};struct attribute values[8];uint32_t value;
 assert(!put_u32(&attrs,0,7));assert(!attributes(attrs.bytes,attrs.length,values,8));assert(!u32_value(values[0],&value)&&value==7);cases++;
 attrs=(struct message){0};assert(!put_u32(&attrs,1,21));unsigned char unaligned[64];memcpy(unaligned+1,attrs.bytes,attrs.length);
 assert(!attributes(unaligned+1,attrs.length,values,8)&&!u32_value(values[1],&value)&&value==21);cases++;
 assert(!put_u32(&attrs,1,22));assert(attributes(attrs.bytes,attrs.length,values,8)==-1&&errno==EBADMSG);cases++;
 attrs=(struct message){0};assert(!put_attribute(&attrs,2,NULL,0)&&!put_attribute(&attrs,2,NULL,0));assert(!attributes(attrs.bytes,attrs.length,values,8)&&values[2].data);cases++;
 attrs=(struct message){0};assert(!put_u32(&attrs,255,1));assert(!attributes(attrs.bytes,attrs.length,values,8));cases++;
 struct nlattr bad={.nla_len=3,.nla_type=1};assert(attributes(&bad,sizeof(bad),values,8)==-1&&errno==EBADMSG);cases++;
 bad.nla_len=500;assert(attributes(&bad,sizeof(bad),values,8)==-1&&errno==EBADMSG);cases++;
 assert(attributes(&bad,3,values,8)==-1&&errno==EBADMSG);cases++;
 attrs=(struct message){0};assert(!put_u32(&attrs,1|NLA_F_NET_BYTEORDER,1));assert(attributes(attrs.bytes,attrs.length,values,8)==-1&&errno==EBADMSG);cases++;
 struct channel_state *state=calloc(1,sizeof(*state));assert(state);state->ifindex=17;assert(!boot_now(&state->scan_start));
 state->frequencies[0].seen=state->frequencies[5].seen=state->frequencies[10].seen=1;
 assert(choose_channel(state)==6);state->bss_count=1;state->bss[0].frequency=2437;state->bss[0].weight=81;assert(choose_channel(state)==1);cases++;
 state->bss_count=2;state->bss[1].frequency=2412;state->bss[1].weight=81;assert(choose_channel(state)==11);cases++;
 state->bss_count=0;
 for(unsigned int i=0;i<=MAX_BSS;i++) {
  struct message message,bss={0};struct nlmsghdr header={.nlmsg_type=42,.nlmsg_seq=1};response(&message,&header,NL80211_CMD_NEW_SCAN_RESULTS);
  unsigned char address[6]={2,0,0,0,(unsigned char)(i>>8),(unsigned char)i};
  assert(!put_u32(&message,NL80211_ATTR_IFINDEX,17)&&!put_attribute(&bss,NL80211_BSS_BSSID,address,6));
  assert(!put_u32(&bss,NL80211_BSS_FREQUENCY,2412)&&!put_u32(&bss,NL80211_BSS_SIGNAL_MBM,(uint32_t)-3500)&&!put_u32(&bss,NL80211_BSS_SEEN_MS_AGO,0));
  assert(!put_attribute(&message,NL80211_ATTR_BSS,bss.bytes,bss.length));
  int ret=bss_reply(state,(unsigned char *)message.bytes+NLMSG_HDRLEN+GENL_HDRLEN,message.length-NLMSG_HDRLEN-GENL_HDRLEN);
  if(i<MAX_BSS)assert(!ret);else assert(ret==-1&&errno==E2BIG);
 }
 assert(state->bss_count==MAX_BSS);cases++;free(state);return cases;
}

int main(void)
{
 int cases=0,base=descriptors();struct cnc_wifi_channel_result result;
 start();assert(!choose(&result,1000));finish();assert(result.channel==1&&result.fresh_bss==1&&result.scan_completed&&!result.scan_error);assert(f.flags==IFF_BROADCAST&&f.scan_frequencies==13&&f.wiphy_queries==2);cases++;
 start();f.initial_type=f.type=NL80211_IFTYPE_AP;assert(!choose(&result,1000));finish();assert(f.type==NL80211_IFTYPE_AP&&f.set_types==2&&!(f.flags&IFF_UP));cases++;
 for(int variant=0;variant<5;variant++) {
  start();if(variant==0)f.ack_first=1;if(variant==1)f.early_event=1;if(variant==2)f.foreign_event=1;if(variant==3)f.boot_stamp=1;if(variant==4)f.signal_unspec=1;
  assert(!choose(&result,1000));finish();assert(result.channel==1&&result.fresh_bss==1&&result.scan_completed);cases++;
 }
 start();f.bss_rows=0;assert(!choose(&result,1000));finish();assert(result.channel==6&&!result.fresh_bss&&result.scan_completed);cases++;
 for(int variant=0;variant<3;variant++) {
  start();if(variant==0)f.stale=1;if(variant==1)f.missing_time=1;if(variant==2)f.stale=f.boot_stamp=1;
  assert(!choose(&result,1000));finish();assert(result.channel==6&&!result.fresh_bss&&result.scan_completed);cases++;
 }
 start();f.bss_rows=3;f.duplicate=1;assert(!choose(&result,1000));finish();assert(result.fresh_bss==1&&result.channel==1);cases++;
 const int restrictions[]={NL80211_FREQUENCY_ATTR_NO_IR,NL80211_FREQUENCY_ATTR_RADAR,NL80211_FREQUENCY_ATTR_NO_20MHZ,NL80211_FREQUENCY_ATTR_INDOOR_ONLY};
 for(unsigned int i=0;i<sizeof(restrictions)/sizeof(*restrictions);i++) { start();f.bss_rows=0;f.forbidden=BIT(5);f.forbid_attribute=restrictions[i];assert(!choose(&result,1000));finish();assert(result.channel==1);cases++; }
 start();f.bss_rows=0;f.disabled=BIT(5);assert(!choose(&result,1000));finish();assert(result.channel==1&&f.scan_frequencies==12);cases++;
 start();f.bss_rows=0;f.late_forbidden=BIT(5);assert(!choose(&result,1000));finish();assert(result.channel==1&&f.wiphy_queries==2);cases++;
 const int errors[]={EBUSY,EOPNOTSUPP,ECANCELED,ETIMEDOUT};
 for(unsigned int i=0;i<4;i++) {
  start();if(errors[i]==ECANCELED)f.aborted=1;else if(errors[i]==ETIMEDOUT)f.silent_scan=1;else f.scan_error=errors[i];
  assert(!choose(&result,50));finish();assert(result.channel==6&&result.scan_error==errors[i]&&!result.scan_completed&&!result.fresh_bss&&f.flags==IFF_BROADCAST);cases++;
 }
 for(int variant=0;variant<12;variant++) {
  start();int error;
  switch(variant) {
   case 0:f.no_ap=1;error=EOPNOTSUPP;break;case 1:f.no_group=1;error=EOPNOTSUPP;break;
   case 2:f.disabled=(1<<13)-1;error=ENETUNREACH;break;case 3:f.bad_family=1;error=EBADMSG;break;
   case 4:f.bad_frequency=1;error=EBADMSG;break;case 5:f.other_phy=1;error=ENETUNREACH;break;
   case 6:f.bad_sender=1;error=EBADMSG;break;case 7:f.oversized=1;error=EMSGSIZE;break;
   case 8:f.interrupted=1;error=EAGAIN;break;case 9:f.no_data=1;error=ETIMEDOUT;break;
   case 10:f.wrong_sequence=1;error=ETIMEDOUT;break;default:f.scan_error=EPERM;error=EPERM;
  }
  assert(choose(&result,100)==-1&&errno==error);finish();assert(!result.channel&&!result.scan_completed&&!(f.flags&IFF_UP));cases++;
 }
 for(int variant=0;variant<5;variant++) {
  start();f.initial_type=f.type=NL80211_IFTYPE_AP;
  if(variant==0)f.up_error=1;if(variant==1)f.down_error=1;if(variant==2)f.type_error=1;if(variant==3)f.restore_error=1;if(variant==4)f.restore_always=1;
  assert(choose(&result,1000)==-1&&errno==EIO);finish();assert(!result.channel&&!(f.flags&IFF_UP));if(variant!=4)assert(f.type==NL80211_IFTYPE_AP);cases++;
 }
 start();f.flags|=IFF_UP;assert(choose(&result,100)==-1&&errno==EBUSY);finish();assert(f.flags&IFF_UP);cases++;
 for(int point=1;point<=10;point++) {
  start();f.fail_at=point;assert(choose(&result,100)==-1&&errno==EIO);finish();assert(!result.channel&&!(f.flags&IFF_UP)&&descriptors()==base);cases++;
 }
 start();assert(cnc_wifi_select_ap_channel("",100,&result)==-1&&errno==EINVAL);finish();cases++;
 start();assert(cnc_wifi_select_ap_channel("wlan1",0,&result)==-1&&errno==EINVAL);finish();cases++;
 int saved=dup(0);assert(saved>=0&&!close(0));start();assert(!choose(&result,1000));finish();assert(dup2(saved,0)==0);close(saved);cases++;
 start();f.initial_type=f.type=NL80211_IFTYPE_AP;f.scan_interrupted=1;assert(choose(&result,1000)==-1&&errno==EAGAIN);finish();assert(!result.channel&&!(f.flags&IFF_UP)&&f.type==NL80211_IFTYPE_AP);cases++;
 start();f.no_ack=1;assert(choose(&result,30)==-1&&errno==ETIMEDOUT);finish();assert(!result.channel);cases++;
 start();f.bad_index=1;assert(choose(&result,100)==-1&&errno==EBADMSG);finish();assert(!result.channel);cases++;
 start();f.done_error=1;assert(choose(&result,100)==-1&&errno==EIO);finish();assert(!result.channel);cases++;
 start();f.no_data=f.storm=1;int64_t started=channel_now();assert(choose(&result,30)==-1&&errno==ETIMEDOUT);finish();assert(channel_now()-started<1000);cases++;
 cases+=components();
 assert(descriptors()==base);printf("PASSED_CASES=%d\n",cases);return 0;
}
