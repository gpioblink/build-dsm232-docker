/* Reuse only the existing hardware/time thunks and raw syscall helpers. */
#define RI_IO_ONLY
#include "sdk-ri-probe.c"
#include "sha-vectors.h"
extern unsigned int sdk_sha_case(unsigned int,unsigned int,unsigned int *,unsigned char *);
void _start(void)
{
    for(unsigned int global=0;global<2;global++)for(unsigned int cycle=0;cycle<2;cycle++) {
#ifdef RI_LATE
        void *library=dlopen("/sdk-sha-caller.so",2|(global?0x100:0));
        if(!library)finish(41);
        unsigned int (*run)(unsigned int,unsigned int,unsigned int *,unsigned char *)=dlsym(library,"sdk_sha_case");
        if(!run || (!global && dlsym(0,"siiTX")))finish(42);
#else
        unsigned int (*run)(unsigned int,unsigned int,unsigned int *,unsigned char *)=sdk_sha_case;
#endif
        for(unsigned int task=0;task<2;task++)for(unsigned int id=0;id<CNC_SHA_VECTORS;id++) {
            if(task && sha_vectors[id][8])continue;
            unsigned int record[19];unsigned char regs[512];
            if(run(id,task,record,regs))finish(43);
            output(record,sizeof(record));output(regs,sizeof(regs));
        }
#ifdef RI_LATE
        if(dlclose(library))finish(44);
#endif
    }
    finish(0);
}
