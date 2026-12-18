#define RI_IO_ONLY
#include "sdk-ri-probe.c"
#include "repeater-vectors.h"
extern unsigned int sdk_repeater_task(unsigned int,unsigned int *,unsigned char *);
extern unsigned int sdk_repeater_info(unsigned int,unsigned int,unsigned int *,unsigned char *,unsigned char *);
void _start(void)
{
    for(unsigned int global=0;global<2;global++)for(unsigned int cycle=0;cycle<2;cycle++) {
#ifdef RI_LATE
        void *library=dlopen("/sdk-repeater-caller.so",2|(global?0x100:0));
        if(!library)finish(51);
        unsigned int (*task)(unsigned int,unsigned int *,unsigned char *)=dlsym(library,"sdk_repeater_task");
        unsigned int (*info)(unsigned int,unsigned int,unsigned int *,unsigned char *,unsigned char *)=dlsym(library,"sdk_repeater_info");
        if(!task || !info || (!global && dlsym(0,"siiTX")))finish(52);
#else
        unsigned int (*task)(unsigned int,unsigned int *,unsigned char *)=sdk_repeater_task;
        unsigned int (*info)(unsigned int,unsigned int,unsigned int *,unsigned char *,unsigned char *)=sdk_repeater_info;
#endif
        unsigned int record[20];unsigned char regs[512],data[164];
#ifdef RPTR_UNSAFE_ID
        if(info(RPTR_UNSAFE_ID,0,record,regs,data))finish(53);
        finish(54); /* Original guarded overflow must fault before returning. */
#else
        for(unsigned int id=0;id<CNC_REPEATER_TASKS;id++) {
            if(task(id,record,regs))finish(55);
            output(record,sizeof(record));output(regs,sizeof(regs));
            for(unsigned int i=0;i<164;i++)data[i]=0;
            output(data,sizeof(data));
        }
        for(unsigned int entry=0;entry<2;entry++)for(unsigned int id=0;id<CNC_REPEATER_INFO;id++) {
#ifdef RPTR_CONTROL
            if(repeater_info[id][1]>31 || repeater_info[id][7] || repeater_info[id][8])continue;
#endif
            if(info(id,entry,record,regs,data))finish(56);
            output(record,sizeof(record));output(regs,sizeof(regs));output(data,sizeof(data));
        }
#endif
#ifdef RI_LATE
        if(dlclose(library))finish(57);
#endif
    }
    finish(0);
}
