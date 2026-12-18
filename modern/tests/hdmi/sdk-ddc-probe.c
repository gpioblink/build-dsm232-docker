/* The real SDK loader/ARM functions run with a real PROT_NONE page after the
 * exact requested byte count. MMIO/FIFO and elapsed waits are explicit peers.
 */
extern void *mmap(void *,unsigned int,int,int,int,long);
extern int mprotect(void *,unsigned int,int);
extern void *dlopen(const char *,int);
extern void *dlsym(void *,const char *);
extern int dlclose(void *);
int (*ddc_sleep_sink)(unsigned int);
int usleep(unsigned int usecs) {return ddc_sleep_sink?ddc_sleep_sink(usecs):-1;}
int printf(const char *format,...) {return 0;}
int puts(const char *text) {return 0;}
static void finish(unsigned int status) __attribute__((noreturn));
static void finish(unsigned int status)
{
    register unsigned int r0 __asm__("r0")=status;
    register unsigned int r7 __asm__("r7")=1;
    __asm__ volatile("svc 0"::"r"(r0),"r"(r7):"memory");
    __builtin_unreachable();
}
unsigned char *ddc_guarded_buffer(unsigned int length)
{
    static unsigned char *area;
    if(!area) {
        area=mmap(0,8192,3,0x22,-1,0);
        if(area==(void *)-1 || mprotect(area+4096,4096,0))finish(20);
    }
    if(length>255)finish(21);
    return area+4096-length;
}
static void output(const void *data,unsigned int size)
{
    register unsigned int r0 __asm__("r0")=1;
    register const void *r1 __asm__("r1")=data;
    register unsigned int r2 __asm__("r2")=size;
    register unsigned int r7 __asm__("r7")=4;
    __asm__ volatile("svc 0":"+r"(r0):"r"(r1),"r"(r2),"r"(r7):"memory","cc");
    if(r0!=size)finish(22);
}
#ifndef DDC_LATE
extern unsigned int sdk_ddc_case(unsigned int,unsigned int[17]);
#endif
void _start(void)
{
    for(unsigned int scope=0;scope<2;scope++) {
      for(unsigned int cycle=0;cycle<2;cycle++) {
#ifdef DDC_LATE
        void *library=dlopen("/sdk-ddc-caller.so",2|(scope?0x100:0));
        if(!library)finish(23);
        unsigned int (*run)(unsigned int,unsigned int *)=dlsym(library,"sdk_ddc_case");
        if(!run || (!scope && (dlsym(0,"EDID_ERROR") || dlsym(0,"TmpD") ||
            dlsym(0,"hlReadByte_8BA") || dlsym(0,"siiWriteBlockHDMI"))))finish(24);
#else
        unsigned int (*run)(unsigned int,unsigned int *)=sdk_ddc_case;
#endif
        for(unsigned int id=0;id<22;id++) {
#ifdef DDC_BEFORE
            if(id==0 || id==16 || id==20 || id==21)continue;
#endif
#ifdef DDC_ZERO
            if(id)continue;
#endif
            unsigned int record[17];
            if(run(id,record))finish(25);
            output(record,sizeof(record));
        }
#ifdef DDC_LATE
        if(dlclose(library))finish(26);
#endif
      }
    }
    finish(0);
}
