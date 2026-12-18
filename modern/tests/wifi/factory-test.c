// SPDX-License-Identifier: GPL-2.0-only
/* Complete production factory reader with real files; selected syscall errors
 * are explicit fixtures. CRC fixtures use the exact saved SDK CRC function. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "factory-env.h"
unsigned long mycrc32(unsigned long,const unsigned char *,unsigned int);
static struct {int failure,opens,reads,closes;size_t total;} io;
static int reader_open(const char *path,int flags)
{
	io.opens++;
	assert((flags&O_ACCMODE)==O_RDONLY);
	assert((flags&(O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK))==(O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
	if(io.failure==1){errno=EACCES;return -1;}
	int fd=open(path,flags);
	if(fd>=0)assert(fcntl(fd,F_GETFD)&FD_CLOEXEC);
	return fd;
}
static int reader_stat(int fd,struct stat *status)
{
	if(io.failure==2){errno=EIO;return -1;}
	return fstat(fd,status);
}
static ssize_t reader_read(int fd,void *data,size_t size)
{
	io.reads++;
	if(io.failure==3&&io.reads==1){errno=EINTR;return -1;}
	if(io.failure==4&&io.total>=17){errno=EIO;return -1;}
	if(io.failure==5&&io.total>=17)return 0;
	if(io.failure>=3&&io.failure<=6&&size>17)size=17;
	ssize_t count=read(fd,data,size);if(count>0)io.total+=count;return count;
}
static int reader_close(int fd)
{
	io.closes++;int ret=close(fd);
	if(io.failure==7){errno=EIO;return -1;}
	return ret;
}
#define open reader_open
#define fstat reader_stat
#define read reader_read
#define close reader_close
#include "factory-env.c"
#undef open
#undef fstat
#undef read
#undef close

static unsigned int cases;
#define DONE() do {cases++;} while(0)
static void checksum(unsigned char *image)
{
	uint32_t crc=(uint32_t)mycrc32(0,image+4,CNC_FACTORY_ENV_BYTES-4);
	image[0]=crc;image[1]=crc>>8;image[2]=crc>>16;image[3]=crc>>24;
}
static void fixture(unsigned char *image,const char *entries,size_t count)
{
	assert(count<=CNC_FACTORY_ENV_BYTES-4);
	memset(image,0,CNC_FACTORY_ENV_BYTES);memcpy(image+4,entries,count);checksum(image);
}
static void write_image(const char *path,const unsigned char *image,size_t count)
{
	int fd=open(path,O_WRONLY|O_TRUNC);assert(fd>=0);
	assert(write(fd,image,count)==(ssize_t)count);assert(!close(fd));memset(&io,0,sizeof(io));
}
int main(void)
{
	unsigned char image[CNC_FACTORY_ENV_BYTES+1],saved[CNC_FACTORY_ENV_BYTES];
	struct cnc_factory_env env;
	char value[CNC_FACTORY_ENV_BYTES+1],mode[16],path[]="/tmp/cnc-factory-XXXXXX",linkpath[128];
	int first,fd;
	static const char legacy[]="\0wifimode=sta\0FIRST_BOOT=1\0country=US\0wifiaddr=02:11:22:aa:bb:cc\0";
	fixture(image,legacy,sizeof(legacy));
	assert(!cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES));
	assert(cnc_factory_env_get(&env,"wifimode",value,sizeof(value))==3&&!strcmp(value,"sta"));DONE();
	assert(cnc_factory_env_get(&env,"wifiaddr",value,sizeof(value))==17&&!strcmp(value,"02:11:22:aa:bb:cc"));DONE();
	assert(cnc_factory_env_get(&env,"country",value,sizeof(value))==2&&!strcmp(value,"US"));DONE();
	assert(!cnc_factory_env_parse(&env,env.image,sizeof(env.image)));
	assert(cnc_factory_env_get(&env,"wifimode",value,sizeof(value))==3);DONE();
	fixture(image,"wifimode=ap\0FIRST_BOOT=0\0",25);
	assert(!cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES));
	assert(cnc_factory_env_get(&env,"wifimode",value,sizeof(value))==2&&!strcmp(value,"ap"));DONE();
	fixture(image,"\0a=first\0a=second\0a_more=third\0",31);
	assert(!cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES));
	assert(cnc_factory_env_get(&env,"a",value,sizeof(value))==5&&!strcmp(value,"first"));DONE();
	fixture(image,"\0ignored\0prefix_more=x\0prefix=a=b c\0empty=\0",42);
	assert(!cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES));
	assert(cnc_factory_env_get(&env,"prefix",value,sizeof(value))==5&&!strcmp(value,"a=b c"));DONE();
	assert(!cnc_factory_env_get(&env,"empty",value,sizeof(value))&&!value[0]);DONE();
	memset(value,'x',sizeof(value));assert(cnc_factory_env_get(&env,"absent",value,sizeof(value))==-1&&errno==ENOENT&&!value[0]);DONE();
	assert(cnc_factory_env_get(&env,"prefix",value,6)==5&&!strcmp(value,"a=b c"));DONE();
	assert(cnc_factory_env_get(&env,"prefix",value,5)==-1&&errno==EMSGSIZE&&!value[0]);DONE();
	assert(cnc_factory_env_get(&env,"empty",value,1)==0&&!value[0]);DONE();
	assert(cnc_factory_env_get(&env,"prefix",value,0)==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_get(&env,"",value,sizeof(value))==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_get(&env,"a=b",value,sizeof(value))==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_get(NULL,"a",value,sizeof(value))==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_get(&env,NULL,value,sizeof(value))==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_get(&env,"a",NULL,8)==-1&&errno==EINVAL);DONE();
	fixture(image,"",1);assert(!cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES));
	assert(cnc_factory_env_get(&env,"country",value,sizeof(value))==-1&&errno==ENOENT);DONE();
	assert(cnc_factory_env_parse(NULL,image,CNC_FACTORY_ENV_BYTES)==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_parse(&env,NULL,CNC_FACTORY_ENV_BYTES)==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES-1)==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES+1)==-1&&errno==EINVAL);DONE();
	fixture(image,legacy,sizeof(legacy));image[0]^=1;
	assert(cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES)==-1&&errno==EBADMSG);DONE();
	checksum(image);image[10]^=1;
	assert(cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES)==-1&&errno==EBADMSG);DONE();
	memset(image+4,'x',CNC_FACTORY_ENV_BYTES-4);checksum(image);
	assert(cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES)==-1&&errno==EBADMSG);DONE();
	image[CNC_FACTORY_ENV_BYTES-1]=0;checksum(image);
	assert(cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES)==-1&&errno==EBADMSG);DONE();
	image[CNC_FACTORY_ENV_BYTES-2]=0;checksum(image);
	assert(!cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES));DONE();
	memset(image+4,0xff,CNC_FACTORY_ENV_BYTES-4);memcpy(image+4,legacy,sizeof(legacy));checksum(image);
	assert(!cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES));
	assert(cnc_factory_env_get(&env,"wifimode",value,sizeof(value))==3);DONE();
	/* Independent SDK CRC function validates random complete payloads. */
	uint32_t random=0x73928410;
	for(unsigned int vector=0;vector<256;vector++) {
		for(unsigned int i=4;i<CNC_FACTORY_ENV_BYTES;i++) {random=random*1664525U+1013904223U;image[i]=random>>24;}
		if(vector&1)image[CNC_FACTORY_ENV_BYTES-2]=image[CNC_FACTORY_ENV_BYTES-1]=0;
		checksum(image);
		if(!cnc_factory_env_parse(&env,image,CNC_FACTORY_ENV_BYTES)) {
			int ret=cnc_factory_env_get(&env,"wifimode",value,sizeof(value));assert(ret>=0||errno==ENOENT);
		}
	}
	DONE();
	fd=mkstemp(path);assert(fd>=0&&!close(fd));
	fixture(image,legacy,sizeof(legacy));write_image(path,image,CNC_FACTORY_ENV_BYTES);
	assert(!cnc_factory_env_read(&env,path)&&io.opens==1&&io.closes==1&&io.total==CNC_FACTORY_ENV_BYTES);DONE();
	assert(!cnc_factory_wifi(path,0,mode,sizeof(mode),&first)&&!strcmp(mode,"sta")&&first==1);DONE();
	for(int failure=1;failure<=7;failure++) {
		memset(&io,0,sizeof(io));io.failure=failure;
		int ret=cnc_factory_env_read(&env,path);
		if(failure==3||failure==6)assert(!ret&&io.total==CNC_FACTORY_ENV_BYTES);
		else {assert(ret==-1&&!env.valid);assert(cnc_factory_env_get(&env,"wifimode",value,sizeof(value))==-1);}
		assert(io.closes==(failure!=1));DONE();
	}
	write_image(path,image,100);
	assert(cnc_factory_env_read(&env,path)==-1&&errno==ENODATA&&!env.valid);DONE();
	write_image(path,image,CNC_FACTORY_ENV_BYTES+1);
	assert(!cnc_factory_env_read(&env,path)&&io.total==CNC_FACTORY_ENV_BYTES);DONE();
	memset(&io,0,sizeof(io));
	assert(cnc_factory_env_read(&env,"/tmp/cnc-factory-not-present")==-1&&errno==ENOENT&&!env.valid);DONE();
	assert(cnc_factory_env_read(&env,"/tmp")==-1&&errno==EINVAL);DONE();
	snprintf(linkpath,sizeof(linkpath),"%s.link",path);assert(!symlink(path,linkpath));
	assert(cnc_factory_env_read(&env,linkpath)==-1&&errno==ELOOP);assert(!unlink(linkpath));DONE();
	assert(!mkfifo(linkpath,0600));assert(cnc_factory_env_read(&env,linkpath)==-1&&errno==EINVAL);assert(!unlink(linkpath));DONE();
	int saved_stdin=dup(0);assert(saved_stdin>=0);assert(!close(0));
	assert(!cnc_factory_env_read(&env,path));assert(dup2(saved_stdin,0)==0&&!close(saved_stdin));DONE();
	assert(cnc_factory_env_read(&env,NULL)==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_env_read(NULL,path)==-1&&errno==EINVAL);DONE();
	static const struct {const char *entries,*mode;int first,error;} modes[]={
		{"\0wifimode=ap\0FIRST_BOOT=0\0","ap",0,0},
		{"\0country=US\0","ap",0,0},
		{"\0wifimode=\0FIRST_BOOT=\0","ap",0,0},
		{"\0wifimode=sta\0FIRST_BOOT=-2147483648\0","sta",INT_MIN,0},
		{"\0wifimode=sta\0FIRST_BOOT=2147483647\0","sta",INT_MAX,0},
		{"\0wifimode=sta\0FIRST_BOOT=2147483648\0",NULL,0,ERANGE},
		{"\0wifimode=sta\0FIRST_BOOT=-2147483649\0",NULL,0,ERANGE},
		{"\0wifimode=sta\0FIRST_BOOT=no\0",NULL,0,EINVAL},
		{"\0wifimode=sta\0FIRST_BOOT=1x\0",NULL,0,EINVAL},
		{"\0wifimode=unknown\0",NULL,0,EINVAL},
	};
	/* The table stores embedded NULs; length ends at its double NUL. */
	for(unsigned int i=0;i<sizeof(modes)/sizeof(*modes);i++) {
		size_t size=1;while(modes[i].entries[size]||modes[i].entries[size-1])size++;
		fixture(image,modes[i].entries,size+1);write_image(path,image,CNC_FACTORY_ENV_BYTES);
		first=123;strcpy(mode,"prior");
		int ret=cnc_factory_wifi(path,0,mode,sizeof(mode),&first);
		if(modes[i].error)assert(ret==-1&&errno==modes[i].error&&!mode[0]&&!first);
		else assert(!ret&&!strcmp(mode,modes[i].mode)&&first==modes[i].first);
		DONE();
	}
	memset(image+4,0,CNC_FACTORY_ENV_BYTES-4);memcpy(image+4,"\0wifimode=",10);memset(image+14,'s',128);checksum(image);
	write_image(path,image,CNC_FACTORY_ENV_BYTES);
	assert(cnc_factory_wifi(path,0,mode,sizeof(mode),&first)==-1&&errno==EMSGSIZE&&!mode[0]);DONE();
	image[0]^=1;write_image(path,image,CNC_FACTORY_ENV_BYTES);
	assert(cnc_factory_wifi(path,0,mode,sizeof(mode),&first)==-1&&errno==EBADMSG&&!mode[0]);DONE();
	memset(&io,0,sizeof(io));assert(!cnc_factory_wifi(NULL,1,mode,sizeof(mode),&first)&&!strcmp(mode,"ap")&&!first&&!io.opens);DONE();
	assert(cnc_factory_wifi(path,1,mode,3,&first)==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_wifi(path,0,mode,sizeof(mode),NULL)==-1&&errno==EINVAL);DONE();
	assert(cnc_factory_wifi(path,0,NULL,sizeof(mode),&first)==-1&&errno==EINVAL);DONE();
	fixture(image,legacy,sizeof(legacy));write_image(path,image,CNC_FACTORY_ENV_BYTES);memcpy(saved,image,CNC_FACTORY_ENV_BYTES);
	assert(!cnc_factory_wifi(path,0,mode,sizeof(mode),&first));
	fd=open(path,O_RDONLY);assert(fd>=0&&read(fd,image,CNC_FACTORY_ENV_BYTES)==CNC_FACTORY_ENV_BYTES&&!close(fd));
	assert(!memcmp(image,saved,CNC_FACTORY_ENV_BYTES));assert(!unlink(path));DONE();
	printf("PASSED_CASES=%u\nCRC_FUZZ_VECTORS=256\n",cases);return 0;
}
