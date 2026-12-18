// SPDX-License-Identifier: GPL-2.0-only
#define main transport_test_main
#include "control-test.c"
#undef main
#include "wifi-ap.c"
static void status(const char *value) { pthread_mutex_lock(&server.lock); strcpy(server.status,value); pthread_mutex_unlock(&server.lock); }
static void *enable(void *unused)
{
 (void)unused;
 for(int i=0;i<1000;i++) {
  pthread_mutex_lock(&server.lock); int ready=server.status_requests>=2; pthread_mutex_unlock(&server.lock);
  if(ready) { status("state=ENABLED\nphy=fixture\n"); return NULL; } usleep(1000);
 }
 assert(!"no pending STATUS requests"); return NULL;
}
int main(void)
{
 start_server(); int descriptors=count_fds(),cases=0;
 status("state=ENABLED\nphy=fixture\n"); assert(!cnc_wifi_ap_wait_enabled(server.path,1000)); cases++;
 const char *bad[]={"state=DISABLED\n","state=NO_IR\n","state=UNKNOWN\n","FAIL\n","state=ENABLED\nstate=ENABLED\n","state=ENABLED"};
 for(unsigned int i=0;i<sizeof(bad)/sizeof(*bad);i++) {
  status(bad[i]); assert(cnc_wifi_ap_wait_enabled(server.path,100)==-1&&errno==(i<3?EHOSTDOWN:EPROTO)); cases++;
 }
 status("state=UNINITIALIZED\n"); pthread_mutex_lock(&server.lock); server.status_requests=0; pthread_mutex_unlock(&server.lock);
 pthread_t thread; assert(!pthread_create(&thread,NULL,enable,NULL)); assert(!cnc_wifi_ap_wait_enabled(server.path,1000)); assert(!pthread_join(thread,NULL)); cases++;
 status("state=COUNTRY_UPDATE\n"); assert(cnc_wifi_ap_wait_enabled(server.path,50)==-1&&errno==ETIMEDOUT); cases++;
 set_mode(REJECT_ATTACH); assert(cnc_wifi_ap_wait_enabled(server.path,100)==-1&&errno==EACCES); set_mode(NORMAL); cases++;
 assert(cnc_wifi_ap_wait_enabled("/not/there",100)==-1&&errno==ENOENT); cases++;
 pthread_mutex_lock(&server.lock); server.hold_status=1; pthread_mutex_unlock(&server.lock);
 assert(cnc_wifi_ap_wait_enabled(server.path,100)==-1&&errno==ETIMEDOUT); cases++;
 assert(cnc_wifi_ap_wait_enabled(server.path,0)==-1&&errno==EINVAL); cases++;
 assert(count_fds()==descriptors); stop_server(); printf("PASSED_CASES=%d\n",cases); return 0;
}
