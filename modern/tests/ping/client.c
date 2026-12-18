// SPDX-License-Identifier: GPL-2.0-only
/* Actual monitor over the real kernel, no socket/route/clock substitutes. */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "wifi-ping.h"
static uint64_t now_ms(void)
{struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;}
int main(int argc,char **argv)
{
 if(argc!=5)return 2;
 struct cnc_wifi_ping *control=NULL;struct cnc_wifi_ping_stats stats={0};
 unsigned int count=(unsigned int)strtoul(argv[3],NULL,10),interval=(unsigned int)strtoul(argv[4],NULL,10);
 if(!count||count>5||!interval||interval>30000)return 2;
 if(cnc_wifi_ping_open(&control,argv[1],!strcmp(argv[2],"auto")?NULL:argv[2],interval,2000)){perror("ping open");return 1;}
 uint64_t start=now_ms(),deadline=start+(uint64_t)interval*count+10000;
 while(now_ms()<deadline) {
  if(cnc_wifi_ping_stats(control,&stats))break;
  if(stats.replies>=count||stats.failures)break;
  usleep(10000);
 }
 if(cnc_wifi_ping_stop(control)){perror("ping stop");return 1;}
 if(cnc_wifi_ping_stats(control,&stats)){perror("ping stats");return 1;}
 if(cnc_wifi_ping_destroy(control)){perror("ping destroy");return 1;}
 printf("PING_PROBES=%" PRIu64 " SENT=%" PRIu64 " REPLIES=%" PRIu64 " FAILURES=%" PRIu64 " CANCELLED=%" PRIu64 " IGNORED=%" PRIu64 " ERROR=%d ELAPSED_MS=%" PRIu64 "\n",
 stats.probes,stats.sent,stats.replies,stats.failures,stats.cancelled,stats.ignored,stats.last_error,now_ms()-start);
 return stats.replies>=count&&!stats.failures?0:1;
}
