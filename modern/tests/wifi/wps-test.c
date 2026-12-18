// SPDX-License-Identifier: GPL-2.0-only
struct sockaddr_un;
static int wps_protocol(const char *,const struct sockaddr_un *);
#define CONTROL_SERVER_HOOK wps_protocol
#define main transport_test_main
#include "control-test.c"
#undef main
#include "wps-server.inc"
static void *wps_allocation(size_t size) { if(wps.alloc_fail) { errno=ENOMEM; return NULL; } return malloc(size); }
#define malloc wps_allocation
#include "wifi-wps.c"
#undef malloc
static char active[256],saved[256];
static void put(const char *path,const char *data)
{ FILE *file=fopen(path,"w"); assert(file); assert(fwrite(data,1,strlen(data),file)==strlen(data)); assert(!fclose(file)); }
static void has(const char *path,const char *text)
{ char buffer[512]={0}; FILE *file=fopen(path,"r"); assert(file); size_t n=fread(buffer,1,sizeof(buffer)-1,file); assert(!fclose(file)); assert(n==strlen(text)&&!strcmp(buffer,text)); }
static struct cnc_wifi_control *begin(int count,int current)
{ put(saved,"previous credentials\n"); unlink(active); wps_reset(active,count,current); return open_control(200); }
static void failure(struct cnc_wifi_control *control,int error,int no_changes)
{
	assert(cnc_wifi_save_wps(control,active,saved)==-1&&errno==error);
	has(saved,"previous credentials\n");
	pthread_mutex_lock(&server.lock); assert(!wps.saves); if(no_changes) assert(!wps.removes); pthread_mutex_unlock(&server.lock);
	cnc_wifi_control_destroy(control);
}
struct wps_job { struct cnc_wifi_control *control; int result,error; };
static void *persist(void *argument)
{ struct wps_job *job=argument; job->result=cnc_wifi_save_wps(job->control,active,saved); job->error=errno; return NULL; }
int main(void)
{
	start_server(); snprintf(active,sizeof(active),"%s/active.conf",server.directory); snprintf(saved,sizeof(saved),"%s/saved.conf",server.directory);
	int descriptors=count_fds(),cases=0; struct cnc_wifi_control *control;
	control=begin(1,0); assert(!cnc_wifi_save_wps(control,active,saved)); has(saved,wps_config); has(active,wps_config);
	pthread_mutex_lock(&server.lock); assert(wps.saves==1&&!wps.removes&&wps.list_calls==2); pthread_mutex_unlock(&server.lock);
	cnc_wifi_control_destroy(control); cases++;
	control=begin(40,3); assert(!cnc_wifi_save_wps(control,active,saved)); has(saved,wps_config);
	pthread_mutex_lock(&server.lock); assert(wps.saves==1&&wps.removes==39&&wps.list_calls>2);
	for(int i=0;i<40;i++) assert(wps.removed[i]==(i!=3)); pthread_mutex_unlock(&server.lock);
	cnc_wifi_control_destroy(control); cases++;
	control=begin(0,-1); failure(control,ENOTCONN,1); cases++;
	control=begin(3,-1); failure(control,ENOTCONN,1); cases++;
	const char *malformed[]={
		"network id / ssid / bssid / flags\n0\tSSID\tany\t[CURRENT]\n",
		"FAIL\n", "network id / ssid / bssid / flags\n0\tSSID\tany\t[CURRENT]",
		"network id / ssid / bssid / flags\n-1\tSSID\tany\t[CURRENT]\n",
		"network id / ssid / bssid / flags\n2147483648\tSSID\tany\t[CURRENT]\n",
		"network id / ssid / bssid / flags\nabc\tSSID\tany\t[CURRENT]\n",
		"network id / ssid / bssid / flags\n0\tSSID any [CURRENT]\n",
		"network id / ssid / bssid / flags\n0\tSSID\t\t[CURRENT]\n",
		"network id / ssid / bssid / flags\n0\tSSID\tany\t[CURRENT]\textra\n",
		"network id / ssid / bssid / flags\n0\tSSID\tany\tCURRENT\n",
		"network id / ssid / bssid / flags\n0\tSSID\tany\t[CURRENT\n",
		"network id / ssid / bssid / flags\n0\tSSID\tany\t[CURRENT][CURRENT]\n",
		"network id / ssid / bssid / flags\n0\tSSID\tany\t[CURRENT]\n1\tOther\tany\t[CURRENT]\n",
		"network id / ssid / bssid / flags\n0\tSSID\tany\t[CURRENT]\n0\tOther\tany\t\n",
		"network id / ssid / bssid / flags\n2\tSSID\tany\t[CURRENT]\n1\tOther\tany\t\n"
	};
	for(unsigned int i=0;i<sizeof(malformed)/sizeof(*malformed);i++) {
		control=begin(1,0); pthread_mutex_lock(&server.lock); wps.bad_page=malformed[i]; pthread_mutex_unlock(&server.lock);
		failure(control,EPROTO,1); cases++;
	}
	const char *statuses[]={"FAIL\n","wpa_state=COMPLETED\n","wpa_state=COMPLETED\nid=1\n","wpa_state=DISCONNECTED\nid=0\n","wpa_state=COMPLETED\nid=0", "wpa_state=COMPLETED\nid=9999999999\n", "wpa_state=COMPLETED\nid=0\nid=0\n"};
	for(unsigned int i=0;i<sizeof(statuses)/sizeof(*statuses);i++) {
		control=begin(1,0); pthread_mutex_lock(&server.lock); wps.bad_status=statuses[i]; pthread_mutex_unlock(&server.lock);
		failure(control,i>=4?EPROTO:ENOTCONN,1); cases++;
	}
	control=begin(3,0); pthread_mutex_lock(&server.lock); wps.changed_after=3; pthread_mutex_unlock(&server.lock);
	failure(control,ENOTCONN,0); pthread_mutex_lock(&server.lock); assert(wps.removes==1); pthread_mutex_unlock(&server.lock); cases++;
	for(int fault=0;fault<4;fault++) {
		control=begin(3,0); pthread_mutex_lock(&server.lock);
		if(fault==0)wps.reject_remove=1; if(fault==1)wps.wrong_remove=1; if(fault==2)wps.reject_save=1; if(fault==3)wps.wrong_save=1;
		pthread_mutex_unlock(&server.lock);
		assert(cnc_wifi_save_wps(control,active,saved)==-1&&errno==EPROTO); has(saved,"previous credentials\n");
		pthread_mutex_lock(&server.lock); assert(wps.saves==(fault>=2)); pthread_mutex_unlock(&server.lock);
		cnc_wifi_control_destroy(control); cases++;
	}
	control=begin(1,0); pthread_mutex_lock(&server.lock); wps.omit_active=1; pthread_mutex_unlock(&server.lock);
	assert(cnc_wifi_save_wps(control,active,saved)==-1&&errno==ENOENT); has(saved,"previous credentials\n"); cnc_wifi_control_destroy(control); cases++;
	control=begin(40,3); pthread_mutex_lock(&server.lock); wps.bad_after=2; wps.bad_page="malformed later page\n"; pthread_mutex_unlock(&server.lock);
	failure(control,EPROTO,1); cases++;
	control=begin(4096,3); pthread_mutex_lock(&server.lock); wps.page_size=4096; pthread_mutex_unlock(&server.lock);
	assert(!cnc_wifi_save_wps(control,active,saved)); has(saved,wps_config);
	pthread_mutex_lock(&server.lock); assert(wps.saves==1&&wps.removes==4095);
	for(int i=0;i<4096;i++) assert(wps.removed[i]==(i!=3)); pthread_mutex_unlock(&server.lock);
	cnc_wifi_control_destroy(control); cases++;
	control=begin(4097,0); pthread_mutex_lock(&server.lock); wps.page_size=4096; pthread_mutex_unlock(&server.lock);
	failure(control,E2BIG,1); cases++;
	control=begin(1,0); wps.alloc_fail=1; failure(control,ENOMEM,1); wps.alloc_fail=0; cases++;
	assert(cnc_wifi_save_wps(NULL,active,saved)==-1&&errno==EINVAL); cases++;
	control=begin(1,0); pthread_mutex_lock(&server.lock); wps.hold_list=1; server.slow_seen=0; pthread_mutex_unlock(&server.lock);
	struct wps_job job={.control=control}; pthread_t worker; assert(!pthread_create(&worker,NULL,persist,&job)); await(&server.slow_seen);
	assert(!cnc_wifi_control_stop(control)); assert(!pthread_join(worker,NULL)&&job.result==-1&&job.error==ESHUTDOWN); has(saved,"previous credentials\n");
	cnc_wifi_control_destroy(control); cases++;
	unlink(active); unlink(saved); assert(count_fds()==descriptors); stop_server(); printf("PASSED_CASES=%d\n",cases); return 0;
}
