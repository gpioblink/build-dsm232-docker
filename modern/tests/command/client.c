// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include "command-control.h"
int main(int argc,char **argv)
{
	struct cnc_command_control *control=NULL;
	int status=0,ret,error;
	if(argc!=4)return 2;
	if(cnc_command_open(&control,(unsigned short)strtoul(argv[1],NULL,10)))return 2;
	ret=cnc_command_request(control,argv[3],(unsigned int)strtoul(argv[2],NULL,10),&status);error=errno;
	cnc_command_destroy(control);
	printf("RESULT=%d ERROR=%d STATUS=%d\n",ret,ret?error:0,status);return ret?1:0;
}
