// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "factory-env.h"
#ifndef CNC_FACTORY_SDK_ENV
#define CNC_FACTORY_SDK_ENV "/dlink/env.sdk"
#endif
int main(int argc,char **argv)
{
	struct cnc_factory_env env;
	char value[CNC_FACTORY_ENV_BYTES];
	int count;
	if (argc>1&&(!strcmp(argv[1],"get")||!strcmp(argv[1],"gets"))) {
		if (argc!=3) {fprintf(stderr,"usage: env get|gets KEY\n");return 2;}
		const char *device=!strcmp(argv[1],"get")?"/dev/mtd1":"/dev/mtd6";
		if (cnc_factory_env_read(&env,device)||(count=cnc_factory_env_get(&env,argv[2],value,sizeof(value)))<0) {
			perror("Factory environment read");return 1;
		}
		if (fwrite(value,1,(size_t)count,stdout)!=(size_t)count||fflush(stdout)) {
			perror("Factory environment output");return 1;
		}
		return 0;
	}
	/* Preserve all SDK write/dump command semantics and argument boundaries.
	 * This read-path adapter does not implement or exercise physical writes. */
	execv(CNC_FACTORY_SDK_ENV,argv);
	perror("SDK environment command");return 1;
}
