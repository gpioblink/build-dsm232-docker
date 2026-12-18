// SPDX-License-Identifier: GPL-2.0-only
/* Test receiver only. Keep the real FIFO open across independent hook writes;
 * its bytes are captured verbatim, without simulating a GUI application. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <unistd.h>
int main(int argc,char **argv)
{
 if(argc!=2)return 2;
 int fd=open(argv[1],O_RDONLY|O_NONBLOCK|O_CLOEXEC);if(fd<0){perror("UI test receiver");return 1;}
 for(;;) {
  struct pollfd descriptor={fd,POLLIN,0};int ret=poll(&descriptor,1,100);
  if(ret<0&&errno==EINTR)continue;
  if(ret<0)return 1;
  if(descriptor.revents&POLLIN) {
   char bytes[256];ssize_t count=read(fd,bytes,sizeof(bytes));
   if(count>0){if(fwrite(bytes,1,(size_t)count,stdout)!=(size_t)count||fflush(stdout))return 1;}
   else if(count<0&&errno!=EAGAIN&&errno!=EINTR)return 1;
  } else if(descriptor.revents&POLLHUP)(void)poll(NULL,0,20);
 }
}
