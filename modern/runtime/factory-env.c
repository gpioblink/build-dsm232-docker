// SPDX-License-Identifier: GPL-2.0-only
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "factory-env.h"

static uint32_t factory_crc(const unsigned char *data, size_t size)
{
	uint32_t crc=UINT32_MAX;
	while (size--) {
		crc^=*data++;
		for (unsigned int i=0;i<8;i++)crc=(crc>>1)^((0U-(crc&1U))&0xedb88320U);
	}
	return crc^UINT32_MAX;
}
static int factory_error(int error) { errno=error;return -1; }
int cnc_factory_env_parse(struct cnc_factory_env *env, const void *image, size_t size)
{
	const unsigned char *bytes=image,*data;
	size_t first,position,length=CNC_FACTORY_ENV_BYTES-4;
	uint32_t crc;
	if (!env)return factory_error(EINVAL);
	env->valid=0;env->first=env->limit=0;
	if (!image||size!=CNC_FACTORY_ENV_BYTES)return factory_error(EINVAL);
	crc=(uint32_t)bytes[0]|((uint32_t)bytes[1]<<8)|((uint32_t)bytes[2]<<16)|((uint32_t)bytes[3]<<24);
	data=bytes+4;
	if (factory_crc(data,length)!=crc)return factory_error(EBADMSG);
	first=(!data[0]&&data[1])?1:0;position=first;
	for (;;) {
		const unsigned char *end=memchr(data+position,0,length-position);
		if (!end)return factory_error(EBADMSG);
		size_t next=(size_t)(end-data)+1;
		/* There must be a complete double-NUL terminator. A leading
		 * single NUL belongs to the SDK's list prefix, not its end. */
		if (next>=length)return factory_error(EBADMSG);
		if (!data[next]) {
			memmove(env->image,image,CNC_FACTORY_ENV_BYTES);
			env->first=first;env->limit=next;env->valid=1;return 0;
		}
		if (next==position+1)return factory_error(EBADMSG);
		position=next;
	}
}
int cnc_factory_env_read(struct cnc_factory_env *env,const char *path)
{
	struct stat status;
	size_t done=0;
	int descriptor,error=0;
	if (!env)return factory_error(EINVAL);
	env->valid=0;env->first=env->limit=0;
	if (!path||!*path)return factory_error(EINVAL);
	descriptor=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
	if (descriptor<0)return -1;
	if (fstat(descriptor,&status))error=errno;
	else if (!S_ISREG(status.st_mode)&&!S_ISCHR(status.st_mode))error=EINVAL;
	while (!error&&done<CNC_FACTORY_ENV_BYTES) {
		ssize_t count=read(descriptor,env->image+done,CNC_FACTORY_ENV_BYTES-done);
		if (count<0&&errno==EINTR)continue;
		if (count<=0) { error=count<0?errno:ENODATA;break; }
		done+=(size_t)count;
	}
	if (close(descriptor)&&!error)error=errno;
	if (error)return factory_error(error);
	return cnc_factory_env_parse(env,env->image,CNC_FACTORY_ENV_BYTES);
}
int cnc_factory_env_get(const struct cnc_factory_env *env,const char *key,char *value,size_t capacity)
{
	size_t key_length,position;
	if (value&&capacity)value[0]=0;
	if (!env||!env->valid||!key||!value||!capacity||env->first>env->limit||env->limit>=CNC_FACTORY_ENV_BYTES-4)
		return factory_error(EINVAL);
	key_length=strnlen(key,CNC_FACTORY_ENV_BYTES);
	if (!key_length||key_length>=CNC_FACTORY_ENV_BYTES||strchr(key,'='))return factory_error(EINVAL);
	position=env->first;
	while (position<env->limit) {
		const unsigned char *entry=env->image+4+position;
		const unsigned char *end=memchr(entry,0,env->limit-position);
		if (!end)return factory_error(EBADMSG);
		size_t size=end-entry;
		if (size>key_length&&entry[key_length]=='='&&!memcmp(entry,key,key_length)) {
			size_t count=size-key_length-1;
			if (count>=capacity)return factory_error(EMSGSIZE);
			memcpy(value,entry+key_length+1,count);value[count]=0;return (int)count;
		}
		position+=size+1;
	}
	return factory_error(ENOENT);
}
int cnc_factory_wifi(const char *path,int temporary_ap,char *mode,size_t capacity,int *first_boot)
{
	struct cnc_factory_env env;
	char value[16],selected[16],*end;
	long parsed=0;
	int count;
	if (mode&&capacity)mode[0]=0;
	if (first_boot)*first_boot=0;
	if (!mode||capacity<4||!first_boot)return factory_error(EINVAL);
	if (temporary_ap) {memcpy(mode,"ap",3);return 0;}
	if (cnc_factory_env_read(&env,path))return -1;
	count=cnc_factory_env_get(&env,"wifimode",selected,sizeof(selected));
	if (count<0&&errno!=ENOENT)return -1;
	if (count<=0)memcpy(selected,"ap",3);
	if (strcmp(selected,"sta")&&strcmp(selected,"ap"))return factory_error(EINVAL);
	count=cnc_factory_env_get(&env,"FIRST_BOOT",value,sizeof(value));
	if (count<0&&errno!=ENOENT)return -1;
	if (count>0) {
		errno=0;parsed=strtol(value,&end,10);
		if (errno==ERANGE||parsed<INT_MIN||parsed>INT_MAX)return factory_error(ERANGE);
		if (end==value||*end)return factory_error(EINVAL);
	}
	memcpy(mode,selected,strlen(selected)+1);*first_boot=(int)parsed;return 0;
}
