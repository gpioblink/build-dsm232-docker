// SPDX-License-Identifier: GPL-2.0-only
/* Production SDK adapter/client, real UDP fixture, concurrent stop/restart. */
#define main client_fixture_main
#include "control-test.c"
#undef main
#include "wifi-syscmd.c"
static void *sdk_request(void *argument)
{
	struct call *call=argument;
	call->ret=mysystem("true");call->error=errno;
	pthread_testcancel();return NULL;
}
static void wait_references(unsigned int count)
{
	for(unsigned int i=0;i<1000;i++) {
		pthread_mutex_lock(&state);unsigned int current=references;pthread_mutex_unlock(&state);
		if(current==count)return;
		usleep(1000);
	}
	assert(0);
}
int main(void)
{
	peer.fd=socket(AF_INET,SOCK_DGRAM,0);assert(peer.fd>=0&&!pipe(peer.cancel));
	struct sockaddr_in address={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK),.sin_port=htons(CNC_COMMAND_PORT)};
	assert(!bind(peer.fd,(struct sockaddr *)&address,sizeof(address)));peer.port=CNC_COMMAND_PORT;
	assert(!pthread_mutex_init(&peer.lock,NULL)&&!pthread_cond_init(&peer.changed,NULL)&&!pthread_create(&peer.thread,NULL,server,NULL));
	int baseline=descriptor_count(),cases=0;
	assert(mysystem("true")==-1&&errno==ENOTCONN);cases++;
	assert(!syscmd_init()&&descriptor_count()==baseline+2);cases++;
	assert(!syscmd_init()&&descriptor_count()==baseline+2);cases++;
	assert(!mysystem("true")&&!references);cases++;
	set_mode(EXIT_ERROR);assert(mysystem("false")==-1&&errno==EREMOTEIO&&!references);cases++;
	set_mode(GOOD);assert(!mysystem("true"));cases++;
	assert(mysystem(NULL)==-1&&errno==EINVAL&&!references);cases++;
	set_mode(SILENT);unsigned int before=requests();pthread_t threads[3];struct call calls[3]={{0}};
	for(unsigned int i=0;i<3;i++)assert(!pthread_create(&threads[i],NULL,sdk_request,&calls[i]));
	wait_request(before+1);wait_references(3);syscmd_fin();
	for(unsigned int i=0;i<3;i++)assert(!pthread_join(threads[i],NULL)&&calls[i].ret==-1&&calls[i].error==ESHUTDOWN);
	assert(!client&&!references&&descriptor_count()==baseline);cases++;
	syscmd_fin();assert(descriptor_count()==baseline);cases++;
	assert(mysystem("true")==-1&&errno==ENOTCONN);cases++;
	set_mode(GOOD);assert(!syscmd_init()&&!mysystem("true"));cases++;
	set_mode(SILENT);before=requests();assert(!pthread_create(&threads[0],NULL,sdk_request,&calls[0]));
	wait_request(before+1);assert(!pthread_cancel(threads[0]));syscmd_fin();
	void *cancelled=NULL;assert(!pthread_join(threads[0],&cancelled)&&cancelled==PTHREAD_CANCELED&&!references&&!client);cases++;
	set_mode(GOOD);assert(!syscmd_init()&&!mysystem("true"));syscmd_fin();assert(descriptor_count()==baseline);cases++;
	assert(write(peer.cancel[1],"x",1)==1&&!pthread_join(peer.thread,NULL));
	close(peer.fd);close(peer.cancel[0]);close(peer.cancel[1]);pthread_cond_destroy(&peer.changed);pthread_mutex_destroy(&peer.lock);
	printf("COMMAND_GLUE_CASES=%d\n",cases);return 0;
}
