// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "wifi-dhcp.h"
#include "wifi-gateway.h"
#ifndef CNC_DHCP_TICKET
#define CNC_DHCP_TICKET "/var/run/cnc-dhcp-XXXXXX"
#endif
#ifndef CNC_DHCP_RESOLV
#define CNC_DHCP_RESOLV "/etc/resolv.conf"
#endif
#ifndef CNC_DHCP_SERVER
#define CNC_DHCP_SERVER "/cavium/dhcp_serverip"
#endif
#ifndef CNC_DHCP_UI
#define CNC_DHCP_UI "/cavium/remotectl_pipe"
#endif
#ifndef CNC_DHCP_UI_MS
#define CNC_DHCP_UI_MS 3000
#endif
#define DHCP_LIST 8
#define DHCP_RECORD 48
static const unsigned char dhcp_magic[8]={'C','N','C','D','H','C','1',0};
struct dhcp_configuration {
 char interface[IF_NAMESIZE],domain[254];
 struct in_addr address,mask,router[DHCP_LIST],dns[DHCP_LIST],server;
 unsigned int routers,servers,server_present;
};
static int dhcp_interface(const char *name)
{
 if(!name||!*name||strnlen(name,IF_NAMESIZE)>=IF_NAMESIZE){errno=EINVAL;return -1;}
 for(const unsigned char *p=(const unsigned char *)name;*p;p++)
  if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||strchr("_.:-",*p))){errno=EINVAL;return -1;}
 return 0;
}
static const char *dhcp_env(const char *name)
{const char *value=getenv(name);return value?value:"";}
static int dhcp_ip_value(struct in_addr address)
{
 uint32_t value=ntohl(address.s_addr);
 return value&&(value>>24)!=0&&value!=UINT32_MAX&&(value>>28)!=14&&(value>>28)!=15;
}
static int dhcp_mask_value(struct in_addr address,struct in_addr mask)
{
 uint32_t hostmask=~ntohl(mask.s_addr),host=ntohl(address.s_addr)&hostmask;
 return !(hostmask&(hostmask+1))&&!(hostmask>1&&(!host||host==hostmask));
}
static int dhcp_address(const char *text,struct in_addr *address)
{
 if(inet_pton(AF_INET,text,address)!=1){errno=EINVAL;return -1;}
 if(!dhcp_ip_value(*address)){errno=EINVAL;return -1;}
 return 0;
}
static int dhcp_list(const char *text,struct in_addr *addresses,unsigned int *count)
{
 size_t length=strnlen(text,DHCP_LIST*16+1);*count=0;
 if(length>DHCP_LIST*16){errno=E2BIG;return -1;}
 while(*text) {
  char item[16];size_t size=0;
  while(*text==' '||*text=='\t')text++;
  if(!*text)break;
  while(text[size]&&text[size]!=' '&&text[size]!='\t')size++;
  if(!size||size>=sizeof(item)||*count==DHCP_LIST){errno=EINVAL;return -1;}
  memcpy(item,text,size);item[size]=0;
  if(dhcp_address(item,&addresses[*count]))return -1;
  (*count)++;text+=size;
 }
 return 0;
}
static int dhcp_parse(struct dhcp_configuration *configuration)
{
 const char *interface=dhcp_env("interface"),*expected=dhcp_env("CNC_DHCP_INTERFACE");
 const char *domain=dhcp_env("domain"),*server=dhcp_env("serverid");
 memset(configuration,0,sizeof(*configuration));
 if(dhcp_interface(interface)||(*expected&&strcmp(interface,expected))){errno=EINVAL;return -1;}
 strcpy(configuration->interface,interface);
 if(dhcp_address(dhcp_env("ip"),&configuration->address)||inet_pton(AF_INET,dhcp_env("subnet"),&configuration->mask)!=1){errno=EINVAL;return -1;}
 if(!dhcp_mask_value(configuration->address,configuration->mask)){errno=EINVAL;return -1;}
 if(dhcp_list(dhcp_env("router"),configuration->router,&configuration->routers)||dhcp_list(dhcp_env("dns"),configuration->dns,&configuration->servers))return -1;
 size_t size=strnlen(domain,sizeof(configuration->domain));
 if(size>=sizeof(configuration->domain)){errno=EINVAL;return -1;}
 for(size_t i=0;i<size;i++)
  if(!((domain[i]>='a'&&domain[i]<='z')||(domain[i]>='A'&&domain[i]<='Z')||(domain[i]>='0'&&domain[i]<='9')||domain[i]=='-'||domain[i]=='.'||domain[i]=='_')){errno=EINVAL;return -1;}
 memcpy(configuration->domain,domain,size+1);
 if(*server){if(dhcp_address(server,&configuration->server))return -1;configuration->server_present=1;}
 return 0;
}
static int dhcp_resolver(const struct dhcp_configuration *configuration,char *text,size_t capacity)
{
 size_t used=0;int count;
 if(configuration->domain[0]) {
  count=snprintf(text,capacity,"search %s\n",configuration->domain);
  if(count<0||(size_t)count>=capacity){errno=EOVERFLOW;return -1;}used=(size_t)count;
 }
 for(unsigned int i=0;i<configuration->servers;i++) {
  char address[INET_ADDRSTRLEN];if(!inet_ntop(AF_INET,&configuration->dns[i],address,sizeof(address)))return -1;
  count=snprintf(text+used,capacity-used,"nameserver %s\n",address);
  if(count<0||(size_t)count>=capacity-used){errno=EOVERFLOW;return -1;}used+=(size_t)count;
 }
 text[used]=0;return (int)used;
}
static int dhcp_replace(const char *path,const char *text,size_t size)
{
 char temporary[256];int fd,error=0;
 if(snprintf(temporary,sizeof(temporary),"%s.XXXXXX",path)>=(int)sizeof(temporary)){errno=ENAMETOOLONG;return -1;}
 fd=mkostemp(temporary,O_CLOEXEC);if(fd<0)return -1;
 if(fchmod(fd,0644))error=errno;
 size_t done=0;
 while(!error&&done<size) {
  ssize_t count=write(fd,text+done,size-done);
  if(count<0&&errno==EINTR)continue;
  if(count<=0){error=count<0?errno:EIO;break;}done+=(size_t)count;
 }
 if(!error&&fsync(fd))error=errno;
 if(close(fd)&&!error)error=errno;
 if(!error&&rename(temporary,path))error=errno;
 unlink(temporary);if(error){errno=error;return -1;}return 0;
}
static int dhcp_verify_network(const struct dhcp_configuration *configuration)
{
 struct ifreq request={0};char gateway[INET_ADDRSTRLEN];int fd,error=0;
 strcpy(request.ifr_name,configuration->interface);
 fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);if(fd<0)return -1;
 if(ioctl(fd,SIOCGIFFLAGS,&request))error=errno;
 else if(!(request.ifr_flags&IFF_UP))error=ENETDOWN;
 if(!error&&ioctl(fd,SIOCGIFADDR,&request))error=errno;
 if(!error&&((struct sockaddr_in *)&request.ifr_addr)->sin_addr.s_addr!=configuration->address.s_addr)error=EADDRNOTAVAIL;
 if(!error&&ioctl(fd,SIOCGIFNETMASK,&request))error=errno;
 if(!error&&((struct sockaddr_in *)&request.ifr_netmask)->sin_addr.s_addr!=configuration->mask.s_addr)error=EADDRNOTAVAIL;
 close(fd);if(error){errno=error;return -1;}
 if(cnc_wifi_gateway(configuration->interface,gateway,sizeof(gateway)))return -1;
 if(configuration->routers) {
  struct in_addr actual;
  if(inet_pton(AF_INET,gateway,&actual)!=1||actual.s_addr!=configuration->router[0].s_addr){errno=ENETUNREACH;return -1;}
 } else if(gateway[0]){errno=ENETUNREACH;return -1;}
 return 0;
}
static int dhcp_verify_resolver(const struct dhcp_configuration *configuration)
{
 char expected[512],actual[513];struct stat status;ssize_t count;int fd,error=0;
 int length=dhcp_resolver(configuration,expected,sizeof(expected));if(length<0)return -1;
 fd=open(CNC_DHCP_RESOLV,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);if(fd<0)return -1;
 if(fstat(fd,&status))error=errno;
 else if(!S_ISREG(status.st_mode))error=EINVAL;
 if(!error) {
  size_t used=0;
  do {
   do {count=read(fd,actual+used,sizeof(actual)-used);}while(count<0&&errno==EINTR);
   if(count<0){error=errno;break;}
   used+=(size_t)count;
  }while(count&&used<sizeof(actual));
  if(!error&&(used!=(size_t)length||memcmp(actual,expected,(size_t)length)))error=EIO;
 }
 close(fd);if(error){errno=error;return -1;}return 0;
}
static void dhcp_put32(unsigned char *bytes,uint32_t value)
{for(unsigned int i=0;i<4;i++)bytes[i]=(unsigned char)(value>>(8*i));}
static uint32_t dhcp_get32(const unsigned char *bytes)
{uint32_t value=0;for(unsigned int i=0;i<4;i++)value|=(uint32_t)bytes[i]<<(8*i);return value;}
static int dhcp_publish(const struct dhcp_configuration *configuration,unsigned int kind,int error)
{
 const char *path=dhcp_env("CNC_DHCP_STATUS");unsigned char record[DHCP_RECORD]={0};struct stat status;int fd,saved=0;
 if(!*path)return 0;
 fd=open(path,O_WRONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
 /* Initial completion retires the private filename. Renewals may verify and
  * notify normally, but must never recreate a retired startup generation. */
 if(fd<0)return errno==ENOENT?0:-1;
 if(fstat(fd,&status))saved=errno;
 else if(!S_ISREG(status.st_mode)||status.st_uid!=geteuid()||(status.st_mode&0777)!=0600||status.st_nlink!=1)saved=EINVAL;
 if(!saved&&flock(fd,LOCK_EX|LOCK_NB))saved=errno;
 memcpy(record,dhcp_magic,8);dhcp_put32(record+8,kind);dhcp_put32(record+12,(uint32_t)error);
 memcpy(record+16,configuration->interface,IF_NAMESIZE);
 memcpy(record+32,&configuration->address,4);memcpy(record+36,&configuration->mask,4);
 if(configuration->routers)memcpy(record+40,&configuration->router[0],4);
 dhcp_put32(record+44,!!configuration->routers);
 if(!saved&&ftruncate(fd,0))saved=errno;
 size_t done=0;
 while(!saved&&done<sizeof(record)) {
  ssize_t count=write(fd,record+done,sizeof(record)-done);
  if(count<0&&errno==EINTR)continue;
  if(count<=0){saved=count<0?errno:EIO;break;}done+=(size_t)count;
 }
 if(close(fd)&&!saved)saved=errno;
 if(saved){errno=saved;return -1;}return 0;
}
static int dhcp_read(int fd,const char *interface,struct dhcp_configuration *configuration)
{
 unsigned char record[DHCP_RECORD+1];struct stat status;ssize_t count;
 if(fstat(fd,&status))return -1;
 if(!S_ISREG(status.st_mode)||status.st_nlink!=1||status.st_uid!=geteuid()||(status.st_mode&0777)!=0600){errno=EINVAL;return -1;}
 if(status.st_size!=DHCP_RECORD){errno=ENODATA;return -1;}
 if(flock(fd,LOCK_SH|LOCK_NB))return -1;
 do {count=pread(fd,record,sizeof(record),0);}while(count<0&&errno==EINTR);
 if(count<0)return -1;
 if(count!=DHCP_RECORD||memcmp(record,dhcp_magic,8)||memcmp(record+16,interface,strlen(interface)+1)){errno=EPROTO;return -1;}
 uint32_t kind=dhcp_get32(record+8),error=dhcp_get32(record+12),routers=dhcp_get32(record+44);
 if(error>4095||routers>1||!kind||kind>3){errno=EPROTO;return -1;}
 if(error){errno=(int)error;return -1;}
 if(kind==3){errno=EPROTO;return -1;}
 memset(configuration,0,sizeof(*configuration));strcpy(configuration->interface,interface);
 memcpy(&configuration->address,record+32,4);memcpy(&configuration->mask,record+36,4);
 memcpy(&configuration->router[0],record+40,4);configuration->routers=routers;
 if(!dhcp_ip_value(configuration->address)||!dhcp_mask_value(configuration->address,configuration->mask)||
    (routers?!dhcp_ip_value(configuration->router[0]):!!configuration->router[0].s_addr)){errno=EPROTO;return -1;}
 return 0;
}
static int dhcp_now(uint64_t *now)
{struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return -1;*now=(uint64_t)t.tv_sec*1000000000+t.tv_nsec;return 0;}
static int dhcp_notify(const char *text)
{
 uint64_t now,deadline;sigset_t blocked,previous,pending;int fd=-1,error=0,was_pending=1;
 if(dhcp_now(&now))return -1;
 deadline=now+(uint64_t)CNC_DHCP_UI_MS*1000000;
 sigemptyset(&blocked);sigaddset(&blocked,SIGPIPE);
 error=pthread_sigmask(SIG_BLOCK,&blocked,&previous);if(error){errno=error;return -1;}
 if(sigpending(&pending)){error=errno;goto out;}was_pending=sigismember(&pending,SIGPIPE);
 for(;;) {
  if(dhcp_now(&now)){error=errno;goto out;}
  if(now>=deadline){error=ETIMEDOUT;goto out;}
  if(fd<0) {
   fd=open(CNC_DHCP_UI,O_WRONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
   if(fd<0) {
    if(errno!=ENXIO&&errno!=EINTR){error=errno;goto out;}
    (void)poll(NULL,0,10);continue;
   }
   struct stat status;
   if(fstat(fd,&status)){error=errno;goto out;}
   if(!S_ISFIFO(status.st_mode)){error=EINVAL;goto out;}
  }
  ssize_t size=write(fd,text,strlen(text));
  if(size==(ssize_t)strlen(text))break;
  if(size>=0){error=EIO;goto out;}
  if(errno==EINTR)continue;
  if(errno!=EAGAIN){error=errno;goto out;}
  struct pollfd descriptor={fd,POLLOUT,0};
  if(poll(&descriptor,1,(int)((deadline-now+999999)/1000000))<0&&errno!=EINTR){error=errno;goto out;}
 }
out:
 if(fd>=0)close(fd);
 if(error==EPIPE&&!was_pending){struct timespec zero={0};(void)sigtimedwait(&blocked,NULL,&zero);}
 int mask_error=pthread_sigmask(SIG_SETMASK,&previous,NULL);if(!error)error=mask_error;
 if(error){errno=error;return -1;}return 0;
}
int cnc_wifi_dhcp_start(const char *interface,unsigned int retries,int (*execute)(char *),int (*stop)(void))
{
 char ticket[]=CNC_DHCP_TICKET,command[256];struct dhcp_configuration configuration;
 int fd=-1,result=-1,error=0,previous_cancel,called=0;
 if(dhcp_interface(interface)||!retries||retries>20||!execute||!stop){errno=EINVAL;return -1;}
 int size=snprintf(command,sizeof(command),"CNC_DHCP_STATUS=%s CNC_DHCP_INTERFACE=%s udhcpc -n -t%u -p /var/run/udhcpc.pid -i %s -s /dlink/udhcp_script/udhcpc.script",ticket,interface,retries,interface);
 if(size<0||(size_t)size>=sizeof(command)){errno=E2BIG;return -1;}
 error=pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous_cancel);if(error){errno=error;return -1;}
 fd=mkostemp(ticket,O_CLOEXEC);if(fd<0)goto out;
 if(fchmod(fd,0600))goto out;
 size=snprintf(command,sizeof(command),"CNC_DHCP_STATUS=%s CNC_DHCP_INTERFACE=%s udhcpc -n -t%u -p /var/run/udhcpc.pid -i %s -s /dlink/udhcp_script/udhcpc.script",ticket,interface,retries,interface);
 if(size<0||(size_t)size>=sizeof(command)){errno=E2BIG;goto out;}
 called=1;
 if(execute(command))goto out;
 if(dhcp_read(fd,interface,&configuration)||dhcp_verify_network(&configuration))goto out;
 result=0;
out:
 error=errno;if(result&&!error)error=EIO;
 if(fd>=0){close(fd);unlink(ticket);}
 if(result&&called&&stop())fprintf(stderr,"Cannot stop DHCP client after setup failure: %s\n",strerror(errno));
 pthread_setcancelstate(previous_cancel,NULL);
 if(previous_cancel==PTHREAD_CANCEL_ENABLE)pthread_testcancel();
 errno=error;return result;
}
int cnc_wifi_dhcp_event(const char *operation,const char *event)
{
 struct dhcp_configuration configuration;char text[512];int error;
 if(!operation){errno=EINVAL;return -1;}
 if(!strcmp(operation,"fail")||!strcmp(operation,"deconfig")||!strcmp(operation,"leasefail")) {
  memset(&configuration,0,sizeof(configuration));const char *interface=dhcp_env("CNC_DHCP_INTERFACE");
  if(!*interface)interface=dhcp_env("interface");
  if(!dhcp_interface(interface))strcpy(configuration.interface,interface);
  error=!strcmp(operation,"deconfig")?ENETDOWN:!strcmp(operation,"leasefail")?ENETUNREACH:EIO;
  int ret=dhcp_publish(&configuration,3,error);
  if(strcmp(operation,"deconfig"))(void)dhcp_notify("dhcp_fail\n");
  return ret;
 }
 if(dhcp_parse(&configuration))return -1;
 if(!strcmp(operation,"check"))return 0;
 if(!strcmp(operation,"dns")) {
  int length=dhcp_resolver(&configuration,text,sizeof(text));return length<0?-1:dhcp_replace(CNC_DHCP_RESOLV,text,(size_t)length);
 }
 if(!strcmp(operation,"server")) {
  char address[INET_ADDRSTRLEN]="";if(configuration.server_present&&!inet_ntop(AF_INET,&configuration.server,address,sizeof(address)))return -1;
  int length=snprintf(text,sizeof(text),"%s\n",address);return dhcp_replace(CNC_DHCP_SERVER,text,(size_t)length);
 }
 if(strcmp(operation,"commit")||!event||(strcmp(event,"bound")&&strcmp(event,"renew"))){errno=EINVAL;return -1;}
 if(dhcp_verify_network(&configuration)||dhcp_verify_resolver(&configuration)||dhcp_notify("net_status 1\n")) {
  error=errno;(void)dhcp_publish(&configuration,3,error);errno=error;return -1;
 }
 return dhcp_publish(&configuration,!strcmp(event,"bound")?1:2,0);
}
