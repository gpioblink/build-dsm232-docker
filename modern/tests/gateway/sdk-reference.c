// SPDX-License-Identifier: GPL-2.0-only
/* Exact old SDK route parser, isolated from its unbounded socket exchange. */
#include <assert.h>
#include "mygateway.c"
int main(int argc,char **argv)
{
 union {struct nlmsghdr alignment;unsigned char bytes[4096];} buffer;
 if(argc!=2)return 2;
 FILE *file=fopen(argv[1],"rb");assert(file);
 size_t length=fread(buffer.bytes,1,sizeof(buffer.bytes),file);assert(!ferror(file)&&!fclose(file));
 struct nlmsghdr *header=(struct nlmsghdr *)buffer.bytes;
 for(;NLMSG_OK(header,length);header=NLMSG_NEXT(header,length)) {
  struct route_info info={0};parseRoutes(header,&info);
 }
 assert(!length);puts(gateway);return 0;
}
